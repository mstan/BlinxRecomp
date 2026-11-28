#!/usr/bin/env python3
"""Build and launch this title through its pinned shared Xbox framework."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
import tomllib

ROOT = Path(__file__).resolve().parents[1]
PROFILE = tomllib.loads((ROOT / 'game.toml').read_text(encoding='utf-8'))
FRAMEWORK = ROOT / PROFILE['framework']['directory']
GENERATED = ROOT / 'build/generated'
REVISION = ROOT / 'config/revisions/ntsc-u'
TOOLS = ROOT / PROFILE['framework'].get('tools_directory', PROFILE['framework']['directory'])
sys.path.insert(0, str(TOOLS / 'tools'))


def shared():
    import native_title
    return native_title


def title_data(mode='play'):
    import copy
    data = copy.deepcopy(PROFILE)
    data['title'] = dict(PROFILE['game'], id='blinx', executable='BlinxRecomp', game_id=PROFILE['game']['title_id'])
    generation = data['generation']
    generation['seeds'] = ['config/revisions/ntsc-u/seeds.json']
    if generation.get('poll_waits'):
        generation['poll_waits'] = 'config/revisions/ntsc-u/' + generation['poll_waits']
    data['build'].update(data['modes'][mode])
    data['mods'].update(registry='src/mods/widescreen.c',
        widescreen_manifest='mods/preloaded/packages/blinx.enhancement.widescreen/1.0.0/manifest.toml',
        widescreen_package='blinx.enhancement.widescreen', widescreen_plugin='blinx.widescreen')
    data['launcher'].update(boxart='assets/launcher/boxart.png', artwork_notice='assets/launcher/NOTICE.md')
    return data


def launcher_paths(local):
    result = dict(local)
    if local.get('launcher_sdl_sdk'):
        result['sdl2_dir'] = local['launcher_sdl_sdk'] / 'cmake'
    return result


def sha(path):
    with path.open('rb') as source:
        return hashlib.file_digest(source, 'sha256').hexdigest()


def executable(name):
    windows = {'cmake': 'C:/Program Files/CMake/bin/cmake.exe',
               'ctest': 'C:/Program Files/CMake/bin/ctest.exe',
               'git': 'C:/Program Files/Git/cmd/git.exe'}
    candidate = windows.get(name)
    if os.name == 'nt' and candidate and Path(candidate).is_file():
        return candidate
    found = shutil.which(name)
    if not found:
        raise ValueError(f'{name} executable missing')
    return found


def run(command, **kwargs):
    subprocess.run([str(value) for value in command], check=True, **kwargs)


def paths():
    config = ROOT / 'local/paths.json'
    if not config.is_file():
        raise ValueError('Create ignored local/paths.json using local-paths.example.json')
    return {key: (ROOT / value).resolve() for key, value in json.loads(config.read_text(encoding='utf-8-sig')).items()}


def check_framework():
    commit = subprocess.check_output([executable('git'), '-C', str(FRAMEWORK), 'rev-parse', 'HEAD'], text=True).strip()
    if commit != PROFILE['framework']['revision']:
        raise ValueError('Framework checkout differs from game.toml; review and update the pin together')
    run([executable('git'), '-C', FRAMEWORK, 'diff', '--quiet', 'HEAD', '--'])
    tools_head = subprocess.check_output([executable('git'), '-C', str(TOOLS), 'rev-parse', 'HEAD'], text=True).strip()
    if tools_head != PROFILE['framework'].get('tools_revision', PROFILE['framework']['revision']):
        raise ValueError('Shared tools differ from the reviewed tools pin')
    run([executable('git'), '-C', TOOLS, 'diff', '--quiet', 'HEAD', '--'])


def check_xbe(local):
    if sha(local['xbe']) != PROFILE['game']['xbe_sha256']:
        raise ValueError('Owned XBE does not match original NTSC Blinx')


def check_generated(directory):
    manifest = json.loads((directory / 'generation.aot-private.json').read_text(encoding='utf-8'))
    if manifest['sha256'] != PROFILE['game']['xbe_sha256'] or manifest['donor'] != PROFILE['generation']['donor_revision']:
        raise ValueError('Generated identity or CPU donor differs from the reviewed profile')
    poll_contract = PROFILE['generation'].get('poll_waits')
    poll_record = manifest.get('poll_waits')
    if poll_contract:
        expected = json.loads((REVISION / poll_contract).read_text(encoding='utf-8'))
        if not poll_record or poll_record.get('version') != 1 or poll_record.get('contract') != expected:
            raise ValueError('Generated native poll contract differs from this title revision')
        digest = hashlib.sha256(json.dumps(expected, sort_keys=True, separators=(',', ':')).encode()).hexdigest()
        units = json.loads((directory / 'gen/pilot_poll_wait_units.json').read_text(encoding='utf-8'))
        if poll_record.get('contract_sha256') != digest or poll_record.get('units') != units:
            raise ValueError('Generated native poll inventory/provenance is inconsistent')
    elif poll_record:
        raise ValueError('Unexpected native poll contract in generated input')
    actual = {path.name for path in (directory / 'gen').iterdir() if path.is_file()}
    if actual != set(manifest['files']):
        raise ValueError('Generated file inventory differs from its manifest')
    for name, expected in manifest['files'].items():
        if Path(name).name != name or sha(directory / 'gen' / name) != expected:
            raise ValueError(f'Changed generated artifact: {name}')
    expected_bindings = json.loads((REVISION / 'binding-records.json').read_text(encoding='utf-8'))
    for family, expected in expected_bindings.items():
        if sha(directory / f'{family}-binding.aot-private.json') != expected:
            raise ValueError(f'{family} revision binding differs from the game-owned record')
    if json.loads((directory / 'function-extents.aot-private.json').read_text(encoding='utf-8')) != json.loads((REVISION / 'function-extents.json').read_text(encoding='utf-8')):
        raise ValueError('Generated original-function recovery evidence differs from this title revision')


def prepare(local):
    GENERATED.mkdir(parents=True, exist_ok=True)
    shutil.copy2(REVISION / 'function-extents.json', GENERATED / 'function-extents.aot-private.json')
    command = shared().prepare_command(ROOT / 'game.toml', title_data(), local, GENERATED)
    env = dict(os.environ)
    env['PYTHONPATH'] = str(local['unicorn'].parent) + os.pathsep + env.get('PYTHONPATH', '')
    run(command, env=env)
    check_generated(GENERATED)


def configure(local, mode):
    # Refresh optional callback effects through the framework's strict,
    # reproducible generator; CPU bodies and binding receipts remain unchanged.
    run([sys.executable, FRAMEWORK / 'tools/native_gpu_callback_effects.py',
         '--xbe', local['xbe'], '--output', GENERATED])
    check_generated(GENERATED)
    options = dict(PROFILE['build'], **PROFILE['modes'][mode])
    mapping = {'PILOT_D3D_SOURCE': 'd3d_source', 'PILOT_DSP_SOURCE': 'dsp_source',
               'PILOT_DSP_LIBRARY': 'dsp_library'}
    if os.name == 'nt':
        mapping.update(PILOT_ADPCM_SOURCE='adpcm_source', PILOT_CALENDAR_KERNEL='calendar_kernel',
                       PILOT_CALENDAR_UNICORN='unicorn', PILOT_CALENDAR_UNICORN_NOTICES='unicorn_notices',
                       PILOT_IO_DEVICE_SNAPSHOT='io_snapshot')
    else:
        if mode != 'play':
            raise ValueError('Native Linux currently supports --mode play')
        mapping.update(PILOT_DXVK_NATIVE='dxvk_native', PILOT_VKD3D='vkd3d', PILOT_FAUDIO='faudio')
    if options.get('PILOT_DISPLAY') == 'LLE':
        mapping.update(PILOT_DISPLAY_LIBRARY='display_library',
                       PILOT_DISPLAY_DEPENDENCIES='display_dependencies')
    if options.get('PILOT_FILES') == 'LLE':
        mapping.update(PILOT_FILES_LIBRARY='files_library',
                       PILOT_FILES_DEPENDENCIES='files_dependencies',
                       PILOT_FILES_HDD='files_hdd')
    for key, value in mapping.items():
        if not local[value].exists():
            raise ValueError(f'Missing local {value}: {local[value]}')
        options[key] = str(local[value])
    if os.name == 'nt' and local.get('launcher_sdl_sdk'):
        options['PILOT_SDL2_DIR'] = str(local['launcher_sdl_sdk'] / 'cmake')
    data = title_data(mode)
    data['build'].update(options, BLINX_GENERATED=str(GENERATED / 'gen'), XBOXLLE_ROOT=str(FRAMEWORK))
    generator = 'Visual Studio 17 2022' if os.name == 'nt' else 'Ninja'
    build_paths = {key: local[key] for key in mapping.values()}
    if os.name == 'nt' and local.get('launcher_sdl_sdk'):
        build_paths['sdl2_dir'] = local['launcher_sdl_sdk'] / 'cmake'
    run(shared().configure_command(data, build_paths, GENERATED, ROOT / 'build' / mode,
        executable('cmake'), generator, 4, ROOT / 'game.toml', cmake_source=ROOT))


def launch(local, args):
    if args.seconds is not None:
        raise ValueError('Elapsed-time cutoffs are unsupported; use finite input or an explicit stop command')
    check_generated(GENERATED)
    binary = ROOT / 'build' / args.mode / ('framework/Release/BlinxRecomp.exe' if os.name == 'nt' else 'framework/BlinxRecomp')
    original_files = PROFILE['modes'][args.mode].get('PILOT_FILES', PROFILE['build']['PILOT_FILES']) == 'LLE'
    if original_files:
        if not local.get('files_hdd', Path()).is_file():
            raise ValueError('files-lle requires its separately provisioned writable HDD')
    elif not local['state_dir'].is_dir() or not local['media_root'].is_dir():
        raise ValueError('Existing state_dir and mounted media_root are required')
    data = title_data(args.mode)
    if args.capture:
        data['runtime']['XLLE_PILOT_PRESENT_CAPTURE_INTERVAL_MS'] = '10000'
    if args.diagnose_loading:
        capture = ROOT/'local/runs'/(str(time.time_ns())+'-loading')
        capture.mkdir(parents=True, exist_ok=False)
        data['runtime'].update(XLLE_PILOT_GPU_CALL_PROFILE='1', XLLE_PILOT_FILE_PROFILE='1', XLLE_PILOT_SERVICE_PROFILE='1',
            XLLE_PILOT_AUDIO_CAPTURE=str(capture/'loading-audio.f32'), XLLE_PILOT_AUDIO_CAPTURE_SECONDS='120',
            XLLE_PILOT_AUDIO_TIMELINE=str(capture/'loading-audio.csv'))
    from mods import resolve, resolve_visual
    def visual(output, **options):
        if any((options.get('height', 0), options.get('supersample', 1) != 1,
                options.get('antialiasing', 'original') != 'original', options.get('anisotropy', 1) != 1,
                options.get('frame_mode', 'original') != 'original')):
            return resolve_visual(output, framework=FRAMEWORK, **options)
        return resolve(options['aspect'], output)
    expected = dict(executable_sha256=sha(binary), framework_revision=PROFILE['framework']['revision'],
        tools_revision=PROFILE['framework'].get('tools_revision', PROFILE['framework']['revision']), definition_sha256=sha(ROOT/'game.toml'),
        generation_sha256=sha(GENERATED/'generation.aot-private.json'))
    options = dict(aspect=args.widescreen, height=args.internal_resolution, supersample=args.supersampling,
        antialiasing=args.antialiasing, anisotropy=args.anisotropy, frame_mode=args.frame_mode, frame_rate=args.frame_rate)
    result = shared().launch_prepared(data, launcher_paths(local), ROOT/'build'/args.mode, binary, expected,
        automated=bool(args.headless or args.replay), source=ROOT/'game.toml', input_replay=args.replay,
        capture=args.capture, visual_options=options, visual_resolver=visual, plan_variable='BLINX_MOD_PLAN',
        launcher=True if args.launcher else False if args.no_launcher else None, launcher_build=ROOT/'build', interpreter='bridge')
    if result:
        text = (Path(result['output'])/'title.log').read_text(encoding='utf-8', errors='replace')
        guards = [line for line in text.splitlines() if ('[PILOT' in line and 'STOP]' in line) or '[FAULT]' in line]
        if guards or result.get('exit_code'):
            raise SystemExit(result.get('exit_code') or 2)


def build_launcher(local):
    from native_title_launcher import build_launcher as build_shared_launcher
    generator = 'Visual Studio 17 2022' if os.name == 'nt' else 'Ninja'
    return build_shared_launcher(ROOT/'game.toml', title_data(), launcher_paths(local), ROOT/'build',
        executable('cmake'), generator, 4)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['doctor', 'adopt', 'prepare', 'configure', 'build', 'build-launcher', 'test', 'run'])
    parser.add_argument('--mode', choices=list(PROFILE['modes']), default='play')
    parser.add_argument('--from-dir', type=Path)
    parser.add_argument('--seconds', type=float)
    parser.add_argument('--headless', action='store_true')
    parser.add_argument('--capture', action='store_true')
    parser.add_argument('--diagnose-loading', action='store_true',
                        help='Record sparse GPU/file timings, service totals and 120 seconds of audio/refill evidence; diagnostic overhead is not a performance benchmark')
    parser.add_argument('--replay', type=Path)
    ui_group = parser.add_mutually_exclusive_group()
    ui_group.add_argument('--launcher', action='store_true', help='Open mod settings, even when Skip launcher is selected')
    ui_group.add_argument('--no-launcher', action='store_true', help='Use explicit CLI mod choices instead of saved launcher preferences')
    parser.add_argument('--widescreen', metavar='ASPECT', help='Enable the widescreen mod: adaptive or ratio such as 21:9 (through 32:9)')
    parser.add_argument('--internal-resolution', type=int, choices=[0, 1080, 1440, 1800, 2160], default=0,
                        help='Internal height; 0 preserves original rendering. Independent of the window size.')
    parser.add_argument('--antialiasing', choices=['original', 'fxaa'], default='original')
    parser.add_argument('--supersampling', type=int, choices=list(range(1, 9)), default=1, help='Per-axis multiplier relative to internal resolution')
    parser.add_argument('--anisotropy', type=int, choices=[1, 2, 4, 8, 16], default=1)
    parser.add_argument('--frame-mode', choices=['original'] + PROFILE['launcher']['frame_modes'], default='original',
                        help='One mutually exclusive frame-rate mod; unsupported title/profile choices are rejected')
    parser.add_argument('--frame-rate', type=int, choices=[60, 120], default=60)
    args = parser.parse_args()
    if args.diagnose_loading and args.action != 'run':
        parser.error('--diagnose-loading is only valid with run')
    if args.seconds is not None and args.seconds <= 0:
        parser.error('--seconds must be positive')
    local = paths()
    check_framework()
    from native_disc import is_disc, prepare_game
    if is_disc(local['xbe']):
        from native_disc_progress import Progress
        local['original_image'] = local['xbe']
        local['xbe'] = prepare_game(ROOT/'build'/args.mode, title_data(args.mode), local['xbe'],
            Progress(PROFILE['game']['name'], visible=args.action == 'run' and not (args.headless or args.replay)))
        local['media_root'] = local['xbe'].parent
    check_xbe(local)
    if args.action == 'adopt':
        if not args.from_dir:
            parser.error('adopt requires --from-dir')
        check_generated(args.from_dir)
        if GENERATED.exists():
            raise ValueError('Private generated directory already exists; adopt will not overwrite it')
        GENERATED.mkdir(parents=True)
        shutil.copytree(args.from_dir / 'gen', GENERATED / 'gen')
        for name in ['generation.aot-private.json', 'identity.aot-private.json', 'function-extents.aot-private.json']:
            shutil.copy2(args.from_dir / name, GENERATED / name)
        # Static title hooks record one binding per hooked function.
        for record in args.from_dir.glob('*-binding.aot-private.json'):
            shutil.copy2(record, GENERATED)
        check_generated(GENERATED)
    elif args.action == 'prepare':
        prepare(local)
    elif args.action == 'build-launcher':
        build_launcher(local)
    elif args.action in ['configure', 'build']:
        configure(local, args.mode)
        if args.action == 'build':
            run([executable('cmake'), '--build', ROOT / 'build' / args.mode, '--config', 'Release', '--parallel', '4'])
    elif args.action == 'test':
        check_generated(GENERATED)
        run([executable('ctest'), '--test-dir', ROOT / 'build' / args.mode, '-C', 'Release', '--output-on-failure'])
    elif args.action == 'run':
        launch(local, args)
    else:
        check_generated(GENERATED)
        print('Reviewed NTSC input, framework pin, generated file hashes and revision bindings verified.')


if __name__ == '__main__':
    try:
        main()
    except (ValueError, OSError, KeyError, subprocess.CalledProcessError) as exc:
        raise SystemExit(str(exc))
