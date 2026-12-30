from pathlib import Path
import os,shutil,subprocess,tempfile,unittest
SOURCE=Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
HARNESS=r"""
#include "BridgeWaterBoundaryBuildTicket.h"
#include <cassert>
#include <random>
#include <type_traits>
int main(){
    using BridgeWaterBoundary::FBuildTicket;
    static_assert(!std::is_copy_constructible<FBuildTicket>::value);
    FBuildTicket Ticket;
    assert(!Ticket.Complete(0));
    const auto A=Ticket.Begin();
    assert(A&&Ticket.Begin()==0);
    Ticket.Invalidate();
    assert(Ticket.Begin()==0); // old physical future still outstanding
    assert(!Ticket.Complete(A+1)); // wrong future doesn't settle active
    assert(!Ticket.Complete(A));
    const auto B=Ticket.Begin();
    assert(B>A&&!Ticket.Complete(A));
    assert(Ticket.Complete(B)&&!Ticket.Complete(B));
    std::mt19937 Rng(17);
    bool Running=false,SameScene=false;
    uint64_t Active=0,Last=0;
    for(int I=0;I<100000;I++){
        switch(Rng()%4){
            case 0:{
                const auto Now=Ticket.Begin();
                if(Running){assert(Now==0);break;}
                assert(Now>Last);Active=Last=Now;Running=SameScene=true;break;
            }
            case 1:Ticket.Invalidate();SameScene=false;break;
            case 2:
                if(Running){
                    assert(Ticket.Complete(Active)==SameScene);
                    assert(!Ticket.Complete(Active));Running=false;
                }
                break;
            case 3:assert(!Ticket.Complete(Last+1));break;
        }
    }
}
"""
class WaterBoundaryTicketTests(unittest.TestCase):
    def test_actual_ticket(self):
        compiler=os.environ.get("CXX") or shutil.which("c++")
        if not compiler:self.skipTest("C++ compiler unavailable")
        with tempfile.TemporaryDirectory() as d:
            p=Path(d);(p/"h.cpp").write_text(HARNESS)
            r=subprocess.run([compiler,"-std=c++17","-Wall","-Wextra","-Werror","-pedantic","-I",str(SOURCE),str(p/"h.cpp"),"-o",str(p/"h")],capture_output=True,text=True)
            self.assertEqual(r.returncode,0,r.stderr)
            subprocess.run([str(p/"h")],check=True)
    def test_actual_future_and_reset_gate(self):
        cpp=(SOURCE/"BridgeWaterBoundaryTint.cpp").read_text()
        def order(s,*tokens):
            i=0
            for t in tokens:i=s.index(t,i)+len(t)
        reset=cpp[cpp.index("void FBridgeWaterBoundaryTint::Reset()"):cpp.index("FBridgeWaterBoundaryTint::FAtlas FBridgeWaterBoundaryTint::Build")]
        order(reset,"Sections.Reset()","Texture.Reset()","Info = Bounds","ActiveEdges = 0","BuildTicket.Invalidate()","++Revision","NextBuild = 0.0")
        self.assertNotIn("Building",reset)
        build=cpp[cpp.index("FBridgeWaterBoundaryTint::FAtlas FBridgeWaterBoundaryTint::Build"):cpp.index("void FBridgeWaterBoundaryTint::Update(")]
        order(build,"FAtlas Atlas","Atlas.BuildReceipt = BuildReceipt")
        update=cpp[cpp.index("void FBridgeWaterBoundaryTint::Update("):]
        order(update,"Building.IsValid()","Building.IsReady()","Building.Get()","Building = {}","BuildTicket.Complete(Atlas.BuildReceipt)","Info = Atlas.Info","Texture->UpdateTextureRegions","FPlatformTime::Seconds()","Now < NextBuild","QueuedRevision == Revision","QueuedRevision = Revision","Sections.IsEmpty()","BuildTicket.Begin()","NextBuild = Now + 0.1","Async(EAsyncExecution::ThreadPool","BuildReceipt]() mutable","return Build(MoveTemp(SectionsCopy), MoveTemp(MasksCopy), Origin, MinY, BuildReceipt)")
        self.assertNotIn("Wait(",cpp)
        self.assertEqual(cpp.count("BuildTicket.Invalidate()"),1)
        self.assertEqual(cpp.count("BuildTicket.Complete("),1)
if __name__=="__main__":unittest.main()
