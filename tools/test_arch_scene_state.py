"""Actual wire scene-state owner differential + integration order checks."""
import pathlib, subprocess, tempfile, unittest
from architecture.portable_cpp import compile_contract
S=pathlib.Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
CODE=r'''
#include "BridgeSceneState.h"
#include <cassert>
#include <optional>
#include <random>
struct Env {unsigned Scene; unsigned Value;};
struct Opt:std::optional<Env>{using std::optional<Env>::operator=;void Reset(){reset();}};
int main(){
 BridgeSceneState::TSceneState<Env,Opt> actual;
 unsigned serial=0, ready=0, materials=0;bool meshes=false;Opt pending;
 std::mt19937 r(48291);
 for(int i=0;i<100000;++i){
  unsigned next=r()%101; if(i%31==0)next=0xffffffffu;if(i%61==0)next=0;
  const bool world=(r()%3)!=0, camera=(r()%5)!=0;const int count=r()%5;
  int readWorld=0, readCamera=0, readCount=0, calls=0, expectWorld=0, expectCamera=0, expectCount=0, expectCalls=0;
  unsigned observed=0,wanted=0;
  auto has=[&]{++readWorld;return world;};auto present=[&](const Env& e){++calls;observed=e.Value;};
  switch(r()%7){
   case 0:serial=next;ready=0;materials=next&6u;actual.BeginWorld(next,static_cast<std::uint8_t>(materials));break;
   case 1:serial=ready=0;materials=0;actual.ResetIdentity();break;
   case 2:meshes=true;actual.MarkMeshesReceived();break;
   case 3:meshes=false;actual.ClearMeshes();break;
   case 4:{bool expected=false;if(ready!=serial&&meshes&& (++expectCamera,camera)&& (++expectCount,count)==0){ready=serial;expected=true;}
    assert(actual.PublishReady([&]{++readCamera;return camera;},[&]{++readCount;return count;})==expected);break;}
   case 5:{Env e{next,r()};if(e.Scene==serial&&(++expectWorld,world)){++expectCalls;wanted=e.Value;}
    else if(e.Scene>serial&&(!pending||e.Scene>=pending->Scene))pending=e;
    actual.ReceiveEnvironment(e,has,present);break;}
   case 6:if(pending&&pending->Scene<=serial){if(pending->Scene==serial&&(++expectWorld,world)){++expectCalls;wanted=pending->Value;}pending.Reset();}
     actual.DrainEnvironment(has,present);break;
  }
  if(i%17==0){pending.Reset();actual.DropPendingEnvironment();}
  assert(actual.Serial()==serial&&actual.Ready()==ready&&actual.FluidMaterials()==materials);
  assert(expectCalls==calls&&observed==wanted&&expectWorld==readWorld&&expectCamera==readCamera&&expectCount==readCount);
 }
}
'''
CODE=CODE.replace('Env e{next,r()}','Env e{next,unsigned(r())}')
class SceneOwner(unittest.TestCase):
 def test_actual_owner(self):
  with tempfile.TemporaryDirectory() as t:
   p=pathlib.Path(t)/"test.cpp";p.write_text(CODE)
   for optimized in (False, True):
    exe=compile_contract(p, S, optimized=optimized)
    subprocess.run([str(exe)],check=True)
 def test_source_phases(self):
  v=(S/"BridgeViewer.cpp").read_text();h=(S/"BridgeViewer.h").read_text()
  assert "uint32 SceneSerial" not in h and "PendingEnvironment;" not in h
  def order(s,*ts):
   i=0
   for token in ts:i=s.index(token,i)+len(token)
  order(v,"SceneTransitionLedger.BeginWorld","SceneState.BeginWorld(Serial, NewFluidMaterials)","MinY = NewMinY","ClearTerrain(Transition)","WaterGrid.BeginScene(bNewTopology, bLinked, NewMinY / 16)","OfflineTerrain.SetIdentity(MoveTemp(SaveDirectory), MoveTemp(Dimension))","SceneState.DrainEnvironment","SceneTransitionLedger.CompleteReset")
  order(v,"SceneTransitionLedger.BeginCleanup","MinY = Height = 0","SceneState.ResetIdentity","SceneState.DropPendingEnvironment","ClearTerrain(Transition)")
  order(v,"void ABridgeViewer::ClearTerrain","AtlasAssets.ClearCurrent","SceneState.ClearMeshes","TerrainMaterials.Reset")
  order((S/"BridgeViewerInput.cpp").read_text(),"SceneState.PublishReady","InputState.MarkDirty","SampleDebugStats")
  order((S/"BridgeEnvironment.cpp").read_text(),"Next.NetherBiome = static_cast","SceneState.ReceiveEnvironment")
if __name__=="__main__":unittest.main()
