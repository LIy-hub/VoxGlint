"""Compile the actual engine-independent owner and replay deterministic histories."""
import pathlib, subprocess, tempfile, unittest
from architecture.portable_cpp import compile_contract
ROOT=pathlib.Path(__file__).resolve().parents[1]
SRC=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
CODE=r'''
#include "BridgeQualityFileState.h"
#include <cassert>
#include <string>
#include <random>
struct Stamp { int n=-1; bool operator!=(const Stamp& o) const {return n!=o.n;} };
int main(){
 std::mt19937 rng(20261228); double now=0, next=0, content=0, status=0;
 Stamp oq,od; bool dirty=false,wrote=false; int scene=0; std::string atlas; int writes=0;
 BridgeQualityPolicy::TFilePollState<Stamp> poll;
 BridgeQualityPolicy::TEffectiveStatusState<int,std::string> receipt{};
 for(int i=0;i<100000;++i){
   now+=(rng()%50)/100.0;
   bool begin=now>=next; if(begin)next=now+.10;
   assert(poll.Begin(now)==begin);
   if(begin){bool hasPath=rng()%3, read=rng()%2; Stamp q{int(rng()%13)},d{int(rng()%11)};
     if(hasPath){read=read||now>=content||q!=oq||d!=od;oq=q;od=d;assert(poll.Observe(now,read /* incoming has no effect on result */,q,d)==read);}
     if(read){bool retry=rng()%5==0;content=retry?now:now+1.;poll.CompleteRead(now,retry);}
   }
   switch(rng()%7){
     case 0: dirty=true;receipt.MarkDirty();break;
     case 1: dirty=true;status=0;receipt.MarkImmediate();break;
     case 2: {int n=int(rng()%11);if(n!=scene){scene=n;dirty=true;}receipt.SetScene(n);break;}
     case 3: atlas=std::to_string(rng());dirty=true;receipt.SetAtlas(atlas);break;
     case 4: {dirty=false;receipt.BeginReport(); bool ok=rng()%2; if(!wrote){++writes;wrote=ok;} int called=0;receipt.EnsurePhotoDirectory([&]{++called;return ok;}); assert(called<=1);break;}
     case 5: {bool ok=rng()%2;dirty=!ok;status=now+1.;receipt.CompleteWrite(now,ok);break;}
   }
   assert(receipt.Due(now)==(dirty&&now>=status));assert(receipt.GetScene()==scene);assert(receipt.GetAtlas()==atlas);
 }
 assert(writes > 0 && wrote);
}
'''
# Keep independent incoming read predicate and exact callback count comparison.
CODE=CODE.replace('read=read||now>=content||q!=oq||d!=od;oq=q;od=d;assert(poll.Observe(now,read /* incoming has no effect on result */,q,d)==read);','bool incoming=read;read=read||now>=content||q!=oq||d!=od;oq=q;od=d;assert(poll.Observe(now,incoming,q,d)==read);')
CODE=CODE.replace('if(!wrote){++writes;wrote=ok;} int called=0;','int expected=!wrote; if(!wrote){++writes;wrote=ok;} int called=0;').replace('assert(called<=1);','assert(called==expected);')
# Real FSceneStatus default construction uses member initializers. Use class-like portable scene default.
CODE=CODE.replace('TEffectiveStatusState<int,std::string> receipt{}','TEffectiveStatusState<int,std::string> receipt{}')
class QualityFileState(unittest.TestCase):
 def test_owner_replay(self):
  with tempfile.TemporaryDirectory() as tmp:
   p=pathlib.Path(tmp)/"test.cpp";p.write_text(CODE)
   for optimized in (False, True):
    exe=compile_contract(p, SRC, optimized=optimized)
    subprocess.run([str(exe)],check=True)
 def test_actual_receipt_and_file_order(self):
  s=(SRC/"BridgeQuality.cpp").read_text()
  owner=s[s.index("class FQualityFiles"):s.index("struct FQualityState")]
  for expected in ("ReadSettingsFileStamp(Path)","ReadSettingsFileStamp(DetailsPath)","Poll.Observe","FFileHelper::LoadFileToString(Text, *Path)","WriteEffectiveSettings(Path, Content)"):
   self.assertIn(expected,owner)
  tokens=["State.Files.Begin(Now)","RHIGetMemoryStats(Memory)","State.Files.Observe","State.Files.ReadRequested","State.Files.ReadDetails(State.ActiveDetails, &bRetryRead)","State.Files.CompleteRead","BridgeFrameGeneration::Update","State.EffectiveStatus.Due(Now)","ApplyFields(State, FieldsFor","State.EffectiveStatus.BeginReport","State.Files.HasReportDirectory","State.EffectiveStatus.EnsurePhotoDirectory","State.EffectiveStatus.GetScene","State.Files.WriteEffective("]
  s=s[s.index("void BridgeQuality::Tick()"):]
  offset=0
  for token in tokens:offset=s.index(token,offset)+len(token)
  for old in ("State.NextRead","State.NextStatusWrite","State.LastQualityStamp","State.bStatusDirty","State.bWrotePhotoDir","State.TerrainAtlasReport"):self.assertNotIn(old,s)
if __name__=="__main__":unittest.main()
