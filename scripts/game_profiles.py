"""Per-title facts for the games this port knows, keyed by TITLE_ID in sce_sys/param.sfo.

A version's layers are its packages, the base first and then the updates applied over it; the
last layer's param.sfo is the finished game's.
"""
import hashlib
from pathlib import Path

from ps4_module import parse_sfo

PROFILES = {
    'CUSA57767': {
        'name': 'God of War: Sons of Sparta',
        'region': 'USA',
        'content_id': 'UP9000-CUSA57767_00-SONSOFSPARTAPS40',
        'versions': {
            '1.00': {
                'layers': ({'app_ver': '01.00', 'sfo_version': '01.00', 'update': False},),
                'eboot_sha256': '19e1759adbb8038164bc9c4c40af876ca68fea7c3442034d2b665bbdb9be4a31',
                'folder': 'CUSA57767-1.00',
                'regional_archive': None,
                'extra_files': ('Media/globalgamemanagers.assets',
                                'Media/Resources/unity default resources',
                                'Media/StreamingAssets/aa/catalog.json'),
            },
            '1.01': {
                'layers': ({'app_ver': '01.00', 'sfo_version': '01.00', 'update': False},
                           {'app_ver': '01.01', 'sfo_version': '01.00', 'update': True}),
                'eboot_sha256': 'aafe8a2ab8e55e0044fe371248749026c494a07d6864fbb6a7fa89fe39999d58',
                'folder': 'CUSA57767-1.01',
                'regional_archive': None,
                'update_discmap': 'sce_discmap_patch.plt',
                'extra_files': ('Media/globalgamemanagers.assets',
                                'Media/Resources/unity default resources',
                                'Media/StreamingAssets/aa/catalog.json'),
                'consolidated': {
                    'app_ver': '01.00', 'sfo_version': '01.01', 'update': False,
                    'fingerprints': {
                        'sce_module/libc.prx': 'af714262c46a94403d7fee8291c657333d195bc917ce44079e3b97ea4cd6b5dd',
                        'sce_module/libSceFios2.prx': 'b1ff215f77f73ecf3573b16a673cde085f59b02bc70aa399605211d2c938d670',
                        'Media/Modules/PS4Util.prx': 'fa5a4e7296223ebb5df9b05f3af2193499458e5b8c013b98a0c53624ad378207',
                        'Media/Modules/Il2cppUserAssemblies.prx':
                            '800ac670436e1fd1aa7040817d6231ec99c0cfef0d3a6fb5aa6d29257b6b2fae',
                        'Media/Metadata/global-metadata.dat':
                            '82f70edad70ede037ed9a64e192b5e3d48643fa5d8bf9c803d56e774e4e9753e',
                        'Media/Plugins/CommonDialog.prx': 'aed34edd4a2fd8fe84881577b124c547d01626213fe319e6cd491029e0edf59e',
                        'Media/Plugins/SaveData.prx': '3c8597c82ce41df88e403b2c77efc0580bda26014c2e58f80943fb28fcc3daa8',
                        'Media/Plugins/UnityNpToolkit2.prx': '1e4e4cdab2762784caacfe6721a42162bfcf2256d2d6d43b8730204584e33081',
                        'Media/Plugins/lib_burst_generated.prx':
                            '5ee74e0bf0d2492bab6b6fdbed300bdbcf08409694544dd0d14499c395113f98',
                        'Media/Plugins/libfmod.prx': 'b3b28b5ae319d377ae69090254c129b06d97bd54a4758e4c530998036cc43057',
                        'Media/Plugins/libfmodstudio.prx': '86bb9fa7bc5c5743aee80a7074e3a557bf5dd321b2f7f24174d6f0f3f7ec0aee',
                        'Media/Plugins/libresonanceaudio.prx':
                            '409625e98b1d8ae465dd324f0e2336cc2ae0ad6247a12b1ed22efe22c8591d6a',
                    },
                },
            },
        },
        'entry': 'eboot.bin',
        # The game's own modules linked after the eboot, in init order: libc first, then its
        # libSceFios2 dependency, then the Unity IL2CPP graph (PS4Util before Il2cppUserAssemblies,
        # which imports it). Bare names are under sce_module/.
        'extra_executables': (),
        'modules': ('libc.prx', 'libSceFios2.prx',
                    'Media/Modules/PS4Util.prx', 'Media/Modules/Il2cppUserAssemblies.prx'),
        # What the loader needs to reach game initialization; the Unity player also needs
        # Media/globalgamemanagers* and the Media data tree at boot, unpacked with --scope full.
        'core_patterns': ('eboot.bin', 'sce_module/*', 'sce_sys/*', '*.plt',
                          'Media/Modules/*', 'Media/Plugins/*', 'Media/Metadata/*',
                          'Media/boot.config', 'Media/ScriptingAssemblies.json',
                          'Media/RuntimeInitializeOnLoads.json', 'Media/globalgamemanagers'),
    },
}


def title_id(game):
    """TITLE_ID of a game folder, or None."""
    try:
        return parse_sfo((Path(game) / 'sce_sys' / 'param.sfo').read_bytes()).get('TITLE_ID')
    except (OSError, ValueError, KeyError):
        return None


def profile(game_or_title):
    """The profile for a TITLE_ID or a game folder, or None for an unknown title."""
    key = str(game_or_title)
    if key not in PROFILES:
        key = title_id(game_or_title) or ''
    return PROFILES.get(key)


def finished_layer(build):
    """The layer whose param.sfo the installed game has."""
    return build['layers'][-1]


def layer_identity(title, layer):
    """(TITLE_ID, APP_VER, VERSION, is an update) of the package a layer is."""
    return title, layer['app_ver'], layer['sfo_version'], layer['update']


def package_identity(info):
    """The identity of a package, as layer_identity() names it, or None when it is not a package of a supported title."""
    sfo = info['param_sfo']
    found = PROFILES.get(sfo.get('TITLE_ID', ''))
    if not found or sfo.get('CONTENT_ID') != found['content_id'] or sfo.get('CATEGORY') not in ('gd', 'gp'):
        return None
    return sfo['TITLE_ID'], sfo.get('APP_VER'), sfo.get('VERSION'), sfo.get('CATEGORY') == 'gp'


def finishing_version(title, identity):
    """The version of `title` whose finished game is the package with this identity, or None."""
    for version, build in PROFILES[title]['versions'].items():
        if layer_identity(title, finished_layer(build)) == identity:
            return version
    return None


def consolidated_version(identity):
    if identity is None:
        return None
    title = identity[0]
    return next((version for version, build in PROFILES[title]['versions'].items()
                 if 'consolidated' in build and layer_identity(title, build['consolidated']) == identity), None)


def sha256(path):
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def check_consolidated(game, sfo):
    identity = package_identity({'param_sfo': sfo})
    version = consolidated_version(identity)
    if version is None:
        return
    profile = PROFILES[identity[0]]
    build = profile['versions'][version]
    for path, expected in ((profile['entry'], build['eboot_sha256']), *build['consolidated']['fingerprints'].items()):
        actual = sha256(Path(game) / path)
        if actual != expected:
            raise ValueError(f'{path}: incompatible SHA-256 {actual}, expected {expected}')


def version_of(game):
    """The profile version whose finished param.sfo matches the game folder, or None."""
    try:
        sfo = parse_sfo((Path(game) / 'sce_sys' / 'param.sfo').read_bytes())
    except (OSError, ValueError):
        return None
    found = PROFILES.get(sfo.get('TITLE_ID', ''))
    if not found or sfo.get('CONTENT_ID') != found['content_id'] or sfo.get('CATEGORY') not in ('gd', 'gp'):
        return None
    version = consolidated_version(package_identity({'param_sfo': sfo}))
    if version is not None:
        return version
    return next((v for v, build in found['versions'].items()
                 if (finished_layer(build)['app_ver'], finished_layer(build)['sfo_version'])
                 == (sfo.get('APP_VER'), sfo.get('VERSION'))), None)


def package_layer(info):
    """(TITLE_ID, profile version, layer index) of the package of a supported build's finished game, or None.

    `info` is what scripts/pkg_info.py reads. The index is the package's place in the build's layers.
    """
    identity = package_identity(info)
    if identity is None:
        return None
    if version := consolidated_version(identity):
        return identity[0], version, 0
    version = finishing_version(identity[0], identity)
    if version is None:
        return None
    return identity[0], version, len(PROFILES[identity[0]]['versions'][version]['layers']) - 1
