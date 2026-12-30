"""Exercise current-pool retirement and exact production GPU command boundaries."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from architecture.portable_cpp import compile_contract

ROOT=Path(__file__).resolve().parents[1]
P=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
STUB=r'''
#pragma once
#include <cassert>
#include <memory>
#include <utility>
#define checkSlow(X) assert(X)
template<typename T> using TSharedPtr=std::shared_ptr<T>;
template<typename T> auto&& MoveTemp(T& V){return std::move(V);}
'''
TEST=r'''
#include "BridgeGpuHudPoolOwner.h"
#include <functional>
#include <vector>
struct Pool {int Status=1; int Id=0; std::vector<int>* Events=nullptr; ~Pool(){ Events->push_back(Id*100+9); }};
int main(int argc,char**){
 TBridgeGpuHudPoolOwner<Pool> Owner;
 std::vector<int> Events;
 std::vector<std::function<void()>> RT,RHI;
 auto Mark=[&](Pool& P){assert(Owner.Current().get()==&P);P.Status=-1;Events.push_back(P.Id*100+1);};
 auto Enqueue=[&](TSharedPtr<Pool>&& P){assert(P->Status==-1);RT.push_back([Retired=MoveTemp(P),&Events]{Events.push_back(Retired->Id*100+2);});assert(!Owner.Current());};
 auto Make=[&](int Id){auto P=std::make_shared<Pool>();P->Id=Id;P->Events=&Events;return P;};
 Owner.Retire(Mark,Enqueue);assert(Events.empty()&&RT.empty());
 auto A=Make(1);Owner.Install(MoveTemp(A));assert(!A&&Owner.Current()->Id==1);
 if(argc>1){Owner.Install(Make(9));return 0;}
 auto* RawCanvas=Owner.Current().get();
 // Existing release command retains the old pool independently, then forwards
 // another exact pool reference to the graphics RHI command.
 RT.push_back([Held=Owner.Current(),&RHI,&Events]{RHI.push_back([Held,&Events]{Events.push_back(Held->Id*100+3);});});
 Owner.Retire(Mark,Enqueue);assert(!Owner.Current()&&RawCanvas->Status==-1&&Events==std::vector<int>({101}));
 Owner.Install(Make(2));assert(Owner.Current()->Id==2&&RawCanvas->Id==1);
 RT.front()();RT.erase(RT.begin());assert(Events==std::vector<int>({101}));
 RT.front()();RT.erase(RT.begin());assert(Events==std::vector<int>({101,102}));
 RHI.front()();RHI.clear();assert(Events==std::vector<int>({101,102,103,109}));
 Owner.Retire(Mark,Enqueue);Owner.Retire(Mark,Enqueue);assert(!Owner.Current()&&RT.size()==1);
 RT.front()();RT.clear();assert(Events==std::vector<int>({101,102,103,109,201,202,209}));
}
'''
class GPUHudPoolTest(unittest.TestCase):
    def test_actual_pool_owner(self):
        with tempfile.TemporaryDirectory() as td:
            q=Path(td);(q/"CoreMinimal.h").write_text(STUB);(q/"test.cpp").write_text(TEST)
            exe=compile_contract(q/"test.cpp", P)
            subprocess.run([str(exe)],check=True,cwd=td)
            self.assertNotEqual(subprocess.run([str(exe),"duplicate"],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,cwd=td).returncode,0)
    def test_real_command_order(self):
        s=(P/"BridgeViewerGpuUi.cpp").read_text()
        def ordered(*anchors):
            prev=0
            for a in anchors:prev=s.index(a,prev)+len(a)
        ordered("bool FBridgeGpuHud::Apply","!MatchesHudViewport(Generation, Dimensions)","MapNamedSharedMemoryRegion","At<int32>(AbandonedOffset)","Reset();","Offer->Generation = Generation","Offer->Create(","At<int32>(StatusOffset).store(bOffered ? 1 : -1, std::memory_order_release)","PoolOwner.Install(MoveTemp(Offer))")
        ordered("void FBridgeGpuHud::Poll","GetCompletedValue()","Completed == MAX_uint64","Slot.State.ReleaseCompleted(Completed)","Offset + ReleasedOffset","Slot.State.IsReady(Sequence, Completed)","Slot.State.Retire(Ready[Index])","ENQUEUE_RENDER_COMMAND(ReleaseMinecraftHudSlot)","[Owner = GpuUi, Index, Value = FenceValue]","FRHICommandListScopedPipeline Graphics","RHICmdList.EnqueueLambda([Owner, Index, Value]","RHISignalManualFence","Pool.Presentation.CommitSelection(Latest)")
        ordered("void FBridgeGpuHud::Reset()","PoolOwner.Retire","Pool.At<int32>(StatusOffset).store(-1, std::memory_order_release)","ENQUEUE_RENDER_COMMAND(RetireMinecraftHudPool)","[Retired = MoveTemp(Pool)]")
        self.assertIn("FBridgeGpuHud GpuHud;",(P/"BridgeViewer.h").read_text())
        self.assertNotIn("ABridgeViewer", (P/"BridgeGpuHud.h").read_text())
if __name__=="__main__": unittest.main()
