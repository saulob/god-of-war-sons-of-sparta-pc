"""Prepare a runnable game tree from the user's packages.

  game/*.pkg                       the user's packages (read-only)
  game/extracted/<folder>          what one package contains, named after the build it finishes (resumable)
  game/prepared/<folder>           the /app0 tree the loader uses: the build's layers laid over each other (hard links)

A build is its base package and then its updates (scripts/game_profiles.py). <folder> is the build's folder:
CUSA57767-1.00 or CUSA57767-1.01 for CUSA57767. A package that several builds share (the base) is extracted once.

Usage: python scripts/prepare_game.py [--title CUSA57767] [--version 1.01] [--scope core|full] [--game-root DIR]
"""
import argparse
import json
from pathlib import Path
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import game_profiles  # noqa: E402
import game_view  # noqa: E402
import pkg_info  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


def fail(message):
    print(f'error: {message}', file=sys.stderr)
    sys.exit(1)


def find_build_packages(game_root, title, version):
    """The build to prepare and its packages, one per layer: (title, version, profile, [(path, info), ...]).

    A build needs either its consolidated package or one package per layer.
    """
    by_identity = {}
    for path in sorted(game_root.glob('*.pkg')):
        try:
            info = pkg_info.inspect(str(path))
        except (OSError, ValueError) as error:
            fail(f'{path.name}: {error}')
        identity = game_profiles.package_identity(info)
        if identity is None:
            print(f'skipped: {path.name} ({pkg_info.title_id(info)} {info["param_sfo"].get("APP_VER")}, '
                  f'{info["param_sfo"].get("CATEGORY")}) is not a package of a supported build')
            continue
        by_identity.setdefault(identity, []).append((path, info))

    builds = []
    for found_title, profile in game_profiles.PROFILES.items():
        if title and found_title != title:
            continue
        for found_version, build in profile['versions'].items():
            if version and found_version != version:
                continue
            found = [by_identity.get(game_profiles.layer_identity(found_title, layer), []) for layer in build['layers']]
            if all(len(candidates) == 1 for candidates in found):
                builds.append((found_title, found_version, profile, [candidates[0] for candidates in found]))
            if 'consolidated' in build:
                identity = game_profiles.layer_identity(found_title, build['consolidated'])
                for package in by_identity.get(identity, []):
                    builds.append((found_title, found_version, profile, [package]))
    if not builds:
        wanted = ' '.join(x for x in (title, version) if x)
        fail(f'no complete supported build{" for " + wanted if wanted else ""} in {game_root}')
    if len(builds) > 1:
        names = ', '.join(f'{t} {v}' for t, v, _, _ in builds)
        fail(f'the packages offer several installations ({names}); use --version or --packages to choose one')
    return builds[0]


def progress_printer(label):
    last = [-1]

    def report(done, total, rate):
        percent = done * 100 // max(total, 1)
        if percent >= last[0] + 5 or percent == 100 and last[0] != 100:
            last[0] = percent
            print(f'  {label}: {percent:3d}%  {done >> 20} of {total >> 20} MB  {rate:.0f} MB/s', flush=True)
    return report


def extract(pkg_path, target, only, label):
    import pkg_extract
    if pkg_extract.is_extracted(str(pkg_path), str(target), only):
        print(f'  {label}: already extracted ({target})')
        return
    scope = 'everything' if not only else 'executables, modules, metadata'
    print(f'  {label}: extracting {scope} -> {target}', flush=True)
    started = time.time()
    try:
        pkg_extract.extract(str(pkg_path), str(target), progress_printer(label), None, only)
    except (OSError, ValueError) as error:
        fail(f'{label}: extraction failed: {error}')
    print(f'  {label}: done in {time.time() - started:.0f}s')


def write_view_marker(view, version, scope, package=None):
    marker = view / game_view.MARKER
    data = json.loads(marker.read_text())
    if package is not None:
        data['layers'] = [str(package)]
    marker.write_text(json.dumps({**data, 'version': version, 'scope': scope}, indent=2))


def prepare_consolidated(package, view, version, build, only):
    view.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='sos-consolidated-', dir=view.parent) as directory:
        layer = Path(directory)
        extract(package, layer, only, 'consolidated')
        sfo = game_profiles.parse_sfo((layer / 'sce_sys' / 'param.sfo').read_bytes())
        identity = game_profiles.package_identity({'param_sfo': sfo})
        if game_profiles.consolidated_version(identity) != version:
            fail('the extracted param.sfo does not match the consolidated package')
        game_profiles.check_consolidated(layer, sfo)
        required = ('sce_discmap.plt',)
        if only is None:
            required += build['extra_files']
        for name in required:
            if not (layer / name).is_file() or not (layer / name).stat().st_size:
                fail(f'{name} missing or empty')
        game_view.build_view([layer], view, f'{identity[0]} {version}')
        write_view_marker(view, version, 'full' if only is None else 'core', package)
    print(f'ready  : {view} (known consolidated metadata variant, verified {identity[0]} {version})')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--game-root', type=Path, default=ROOT / 'game')
    parser.add_argument('--packages', type=Path, help='directory holding the .pkg files (default: the game root)')
    parser.add_argument('--title', help='title to prepare: CUSA57767')
    parser.add_argument('--version', help='profile version to prepare (CUSA57767: 1.00 or 1.01)')
    parser.add_argument('--scope', choices=('core', 'full'), default='core',
                        help='core: executables, modules and metadata only; full: all game data')
    args = parser.parse_args()
    sys.stdout.reconfigure(errors='replace')

    if args.title and args.title not in game_profiles.PROFILES:
        fail(f'unsupported title {args.title}; supported: {", ".join(game_profiles.PROFILES)}')
    versions = {v for p in game_profiles.PROFILES.values() for v in p['versions']}
    if args.version and args.version not in versions:
        fail(f'unsupported version {args.version}; supported: {", ".join(sorted(versions))}')
    root = args.game_root.resolve()
    packages_dir = (args.packages or args.game_root).resolve()
    title, version, profile, packages = find_build_packages(packages_dir, args.title, args.version)
    build = profile['versions'][version]
    full = args.scope == 'full'
    only = None if full else list(profile['core_patterns'])

    for index, (package, info) in enumerate(packages):
        sfo = info['param_sfo']
        print(f'layer {index}: {package.name}  ({title} APP_VER {sfo.get("APP_VER")}, VERSION {sfo.get("VERSION")}, '
              f'{sfo.get("CATEGORY")})')
        if info['content_id'] != profile['content_id']:
            fail(f'{package.name}: content id {info["content_id"]} does not match the profile')
        if not info['fake_pkg']:
            fail(f'{package.name}: not a fake PKG: it needs console keys and cannot be unpacked here')

    view = root / 'prepared' / build['folder']
    if len(packages) == 1:
        package, info = packages[0]
        if game_profiles.consolidated_version(game_profiles.package_identity(info)) == version:
            try:
                prepare_consolidated(package, view, version, build, only)
            except (OSError, ValueError) as error:
                fail(str(error))
            return

    layers = []
    for index, (package, info) in enumerate(packages):
        owner = game_profiles.finishing_version(title, game_profiles.package_identity(info))
        layers.append(root / 'extracted' / profile['versions'][owner]['folder'])
        extract(package, layers[-1], only, f'layer {index}')

    stats = game_view.build_view(layers, view, f'{title} {version}')
    print(f'view   : {view}  ({stats["link"]} links, {stats["copy"]} copies)')

    problems = []
    if game_profiles.version_of(view) != version:
        problems.append(f'sce_sys/param.sfo is not the finished {version} game')
    eboot = view / profile['entry']
    if not eboot.is_file():
        problems.append(f'{profile["entry"]} missing')
    elif game_profiles.sha256(eboot) != build['eboot_sha256']:
        problems.append(f'{profile["entry"]} sha256 does not match the known {version} build')
    for name in profile['modules']:
        rel = name if '/' in name else f'sce_module/{name}'
        if not (view / rel).is_file():
            problems.append(f'{rel} missing')
    if full:
        if build.get('update_discmap') and not (view / build['update_discmap']).is_file():
            problems.append(f'{build["update_discmap"]} missing')
        for name in build['extra_files']:
            if not (view / name).is_file():
                problems.append(f'{name} missing')
        if build['regional_archive'] and not (view / build['regional_archive']).is_file():
            problems.append(f'{build["regional_archive"]} missing')
    if problems:
        fail('prepared tree is not valid:\n  ' + '\n  '.join(problems))
    scope = 'full' if all(json.loads((layer / '.pkg_extracted').read_text())['only'] is None for layer in layers) else 'core'
    write_view_marker(view, version, scope)
    print(f'ready  : {view}  ({title} {version}, extracted scope {scope})')


if __name__ == '__main__':
    main()
