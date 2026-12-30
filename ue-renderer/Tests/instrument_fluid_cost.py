"""Install an identical measurement point into a disposable benchmark source tree."""
import json
from pathlib import Path
import hashlib
import sys

def instrument(root):
    root=root.resolve()
    p=root/'ue-renderer/Source/MinecraftUEViewer/Private'
    if not (root/'.git').is_file():
        raise ValueError('Use a dedicated worktree')
    f=p/'BridgeQuality.cpp'
    original=f.read_bytes().decode('utf-8')
    source=original.replace('\r\n','\n')
    def insert(old,new):
        nonlocal source
        if source.count(old)!=1: raise ValueError('BridgeQuality.cpp signature changed: '+old)
        source=source.replace(old,new)
    insert('void BridgeQuality::TraceFrame(bool bSceneReady,', '#include "FluidCost.inl"\n\nvoid BridgeQuality::TraceFrame(bool bSceneReady,')
    insert('    static const auto ViewTrace = FSceneViewExtensions::NewExtension<FBridgeQualityTrace>();',
           '    FluidCostCapture::Begin();\n    static const auto ViewTrace = FSceneViewExtensions::NewExtension<FBridgeQualityTrace>();')
    timer='    double GpuMs = FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles());'
    insert(timer,'    if (FluidCostCapture::Tick(Interval*1000., Dims)) return;\n'+timer)
    target=p/'FluidCost.inl'
    script=Path(__file__).resolve().with_name('FluidCost.inl')
    if target.exists(): raise FileExistsError(target)
    target.write_bytes(script.read_bytes())
    f.write_bytes((source.replace('\n','\r\n') if '\r\n' in original else source).encode('utf-8'))
    print(json.dumps({x.name:hashlib.sha256(x.read_bytes()).hexdigest() for x in (target,f)}))
if __name__=='__main__':
    instrument(Path(sys.argv[1]))
