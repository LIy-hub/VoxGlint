"""Opt-in Mac 26.2 study. Requires an existing editor build. Only writes settings in a new clone."""
import json
import os
import shutil
import subprocess
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MC = ROOT / 'fabric-bridge'
UE = ROOT / 'ue-renderer'
MATRIX = [(62, 1), (62, 0), (50, 0), (50, 1), (62, 1)]
POSES = [(-21.5, 51.5, 65, -18), (-23.5, -70.5, 180, 4), (46.5, -16.5, 165, 4)]


def prepare(folder):
    game = folder / 'game'
    game.mkdir()
    (game / 'saves').mkdir()
    for rel in ['saves/PrismFoundry', 'minecraftue-atlas-cache', 'options.txt',
                'minecraftue-graphics.txt', 'minecraftue-settings.properties']:
        src = MC / 'run' / rel
        if src.exists():
            if src.is_symlink() or (src.is_dir() and any(p.is_symlink() for p in src.rglob('*'))):
                raise ValueError('Refusing links in ' + rel)
            subprocess.run(['cp', '-cR', str(src), str(game / rel)], check=True)
    (game / 'minecraftue-quality.txt').write_text('Balanced\n')
    fun = game / 'saves/PrismFoundry/datapacks/prism-foundry/data/prism/function'
    (fun / 'load.mcfunction').write_text("""gamerule minecraft:command_block_output false
gamerule minecraft:spawn_mobs false
gamerule minecraft:advance_time false
difficulty peaceful
time set 10500
weather clear 100000
schedule function prism:qa_check 10t
""")
    (fun / 'qa_check.mcfunction').write_text("""execute unless entity @a run schedule function prism:qa_check 10t
execute if entity @a run function prism:qa_begin
""")
    (fun / 'qa_begin.mcfunction').write_text("""gamemode spectator @a
scoreboard objectives add vg_path dummy
scoreboard players set #step vg_path 0
function prism:qa_step
""")
    lines = ['scoreboard players add #step vg_path 1']
    for i, (x,z,yaw,pitch) in enumerate(POSES):
        t = 240*i
        prefix = 'execute if score #step vg_path matches '
        lines.append(f'{prefix}{t+1} run tp @a {x} 65 {z} {yaw} {pitch}')
        for j, dx in [(120, .09), (180, -.09)]:
            lines.append(f'{prefix}{t+j+1}..{t+j+60} as @a at @s run tp @s ~{dx} ~ ~')
    lines.extend([f'execute if score #step vg_path matches {240*len(POSES)}.. run scoreboard players set #step vg_path 0',
                  'schedule function prism:qa_step 1t'])
    (fun / 'qa_step.mcfunction').write_text('\n'.join(lines)+'\n')
    return game


def configure(game, pair):
    dest = game / 'minecraftue-graphics.txt'
    lines = dest.read_text().splitlines() if dest.exists() else []
    lines = [s for s in lines if s.partition('=')[0].strip() not in ('glassLighting', 'renderScale')]
    tmp = dest.with_suffix('.next')
    tmp.write_text('\n'.join(lines + ['glassLighting='+str(pair[1]), 'renderScale='+str(pair[0])])+'\n')
    tmp.replace(dest)


def build_running():
    return subprocess.run(['pgrep', '-f', 'AutomationTool.dll BuildCookRun|UnrealBuildTool.dll .*Development'],
                          stdout=subprocess.DEVNULL).returncode == 0


def drive(game, session, ue, client, study):
    index, last, deadline = -1, None, time.monotonic()+900
    log = session / 'ue.tsv'
    while not log.exists() and ue.poll() is None and time.monotonic()<deadline:
        time.sleep(.25)
    with log.open() as stream, (session/'route.jsonl').open('w') as record:
        visited = set()
        while client.poll() is None and ue.poll() is None and time.monotonic()<deadline:
            start = stream.tell()
            line = stream.readline()
            if not line.endswith('\n'):
                stream.seek(start)
                time.sleep(.1)
                continue
            r = line.split('\t')
            if r[0]!='F' or r[6:8]!=['1','1'] or r[16]!='1':
                continue
            pose = next((i for i,p in enumerate(POSES) if abs(float(r[10])-p[1])<.6), None)
            if pose is None or pose==last:
                continue
            if index < 0 and pose != 0:
                continue
            if pose==0 and (index < 0 or len(visited)==len(POSES)):
                index += 1
                if index==len(MATRIX):
                    return
                visited.clear()
                configure(game, MATRIX[index])
            last = pose
            visited.add(pose)
            study['concurrentBuild'] |= build_running()
            if index>=0:
                event = dict(frame=int(r[1]), pose=pose, cycle=index, requested=MATRIX[index])
                print(event, flush=True)
                record.write(json.dumps(event)+'\n')
                record.flush()
    raise RuntimeError('Route incomplete. Check game focus, datapack and launch logs.')


def main():
    if shutil.disk_usage(ROOT).free < 2*1024**3:
        raise SystemExit('Insufficient disk headroom for the client and telemetry')
    if subprocess.run(['lsof','-nP','-iTCP:39182','-sTCP:LISTEN'],stdout=subprocess.DEVNULL).returncode==0:
        raise SystemExit('Existing bridge active')
    folder = Path(tempfile.mkdtemp(prefix='vox-prism-')).resolve()
    print(folder, flush=True)
    game = prepare(folder)
    configure(game, MATRIX[0])
    engine = Path(os.environ.get('UE_ROOT',Path.home()/'Downloads/UnrealEngine-5.8.4-release'))/'Engine'
    editor = engine/'Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor'
    env = dict(os.environ, VG_BENCH_DIR=str(game), VG_PRISM_STUDY='1', VG_WEATHER_PROFILE='1', VG_PERF_MIB='4096')
    env.setdefault('JAVA_HOME',str(Path.home()/'.local/share/voxglint/jdk-25-arm64/Contents/Home'))
    env['MCUE_METAL_PROBE_DIR'] = subprocess.check_output(['bash',UE/'EnginePatches/PrepareMetalProbes.sh',
        engine,UE/'Intermediate'],text=True).strip()
    session = Path(subprocess.check_output(['python3','-B',ROOT/'tools/session_perf.py','start','--parent',
        str(os.getpid()),'--game',game,'--version','26.2'],env=env,text=True).strip())
    env['VOXGLINT_SESSION_DIR'] = str(session)
    print(session,flush=True)
    ue = subprocess.Popen([editor,UE/'MinecraftUEViewer.uproject','-game','-windowed','-ResX=1280','-ResY=720',
        '-NoSplash','-noraytracing','-NoLiveCoding','-NoEnginePlugins',
        '-EnablePlugins=ProceduralMeshComponent,Niagara,EnhancedInput,MinecraftAnvil,MinecraftVoxelClipmap',
        '-ABSLOG='+str(folder/'ue.log'),'-BridgeQualityFile='+str(game/'minecraftue-quality.txt'),
        '-BridgeAtlasCacheRoot='+str(game/'minecraftue-atlas-cache')],env=env)
    client = None
    study = dict(concurrentBuild=build_running(), complete=False)
    status = session / 'route.json'
    status.write_text(json.dumps(study))
    try:
        for _ in range(1800):
            if ue.poll() is not None:
                raise RuntimeError('Viewer exited')
            if not subprocess.run(['lsof','-nP','-a','-p',str(ue.pid),'-iTCP:39182','-sTCP:LISTEN'],
                                  stdout=subprocess.DEVNULL).returncode:
                break
            time.sleep(1)
        else:
            raise TimeoutError('Viewer not listening')
        time.sleep(3)
        args = ['./gradlew','--max-workers=2','-I',ROOT/'tools/prism_context.gradle','runClient',
                '-Pminecraft_version=26.2','-PexternalRenderer','-PsingleWindow','-PbridgeViewerPid='+str(ue.pid)]
        if env.get('VG_CACHED_LAUNCH')=='1':
            args.extend(['--offline','-x','downloadAssets'])
        client = subprocess.Popen(args,cwd=MC,env=env)
        drive(game,session,ue,client,study)
        study['complete'] = True
    finally:
        status.write_text(json.dumps(study))
        if ue.poll() is None:
            ue.terminate()
            ue.wait(timeout=45)
        if client and client.poll() is None:
            client.wait(timeout=60)


if __name__=='__main__':
    main()
