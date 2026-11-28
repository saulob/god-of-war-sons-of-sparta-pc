import hashlib
import json
from pathlib import Path
import re
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import game_profiles
import prepare_game


TITLE = 'CUSA57767'
PROFILE = game_profiles.PROFILES[TITLE]
UPDATE = PROFILE['versions']['1.01']
MODULE = 'Media/Modules/PS4Util.prx'


def sfo(app_ver='01.00', version='01.01', category='gd'):
    return dict(TITLE_ID=TITLE, CONTENT_ID=PROFILE['content_id'], APP_VER=app_ver, VERSION=version, CATEGORY=category)


class ConsolidatedPreparationTests(unittest.TestCase):
    def test_package_selection(self):
        packages = SANDBOX / 'packages'
        packages.mkdir()
        consolidated = packages / 'consolidated.pkg'
        consolidated.touch()
        with patch.object(prepare_game.pkg_info, 'inspect', return_value={'param_sfo': sfo()}):
            title, version, _, layers = prepare_game.find_build_packages(packages, TITLE, '1.01')
        self.assertEqual((title, version, [path for path, _ in layers]), (TITLE, '1.01', [consolidated]))

        split = SANDBOX / 'split'
        split.mkdir()
        base, update = split / 'base.pkg', split / 'update.pkg'
        base.touch()
        update.touch()
        with patch.object(prepare_game.pkg_info, 'inspect',
                          side_effect=[{'param_sfo': sfo(version='01.00')}, {'param_sfo': sfo('01.01', '01.00', 'gp')}]):
            _, version, _, layers = prepare_game.find_build_packages(split, TITLE, '1.01')
        self.assertEqual((version, [path for path, _ in layers]), ('1.01', [base, update]))

    def test_preparation_checks_fingerprints_before_replacing_view(self):
        view = SANDBOX / 'prepared' / UPDATE['folder']
        package = SANDBOX / 'synthetic.pkg'
        contents = {'eboot.bin': b'executable', MODULE: b'module'}
        variant = {**UPDATE['consolidated'], 'fingerprints': {MODULE: hashlib.sha256(contents[MODULE]).hexdigest()}}
        synthetic = {**UPDATE, 'consolidated': variant, 'eboot_sha256': hashlib.sha256(contents['eboot.bin']).hexdigest()}

        def extract(_package, directory, _only, _label):
            for name, data in contents.items():
                path = directory / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)

        for name in ('sce_sys/param.sfo', 'sce_discmap.plt', *synthetic['extra_files']):
            contents[name] = b'synthetic data'
        with patch.dict(PROFILE['versions'], {'1.01': synthetic}), patch.object(prepare_game, 'extract', extract), \
                patch.object(game_profiles, 'parse_sfo', return_value=sfo()):
            prepare_game.prepare_consolidated(package, view, '1.01', synthetic, None)
            marker = view / '.sos_view.json'
            before = marker.read_bytes()
            self.assertEqual(json.loads(before)['version'], '1.01')
            self.assertEqual(json.loads(before)['scope'], 'full')
            contents[MODULE] = b'bad module'
            with self.assertRaisesRegex(ValueError, 'incompatible SHA-256'):
                prepare_game.prepare_consolidated(package, view, '1.01', synthetic, None)
            self.assertEqual((view / MODULE).read_bytes(), b'module')
            self.assertEqual(marker.read_bytes(), before)


if __name__ == '__main__':
    folder = Path(sys.argv.pop())
    if not folder.is_absolute() or folder.resolve() != folder or not re.fullmatch(r'sosi_[0-9a-f]{8}', folder.name):
        sys.exit('expected the absolute installer test directory')
    if folder.is_relative_to(ROOT) or ROOT.is_relative_to(folder):
        sys.exit('the test directory must be outside the repository')
    SANDBOX = folder / 'python-preparation'
    SANDBOX.mkdir()
    unittest.main(verbosity=2)
