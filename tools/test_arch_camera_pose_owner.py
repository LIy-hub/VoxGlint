from pathlib import Path
import os, subprocess, tempfile, shutil, unittest
SOURCE=Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
HARNESS=r"""
#include "BridgeCameraPose.h"
#include <cassert>
#include <random>
#include <vector>
struct Vec {
    int X=0,Y=0,Z=0;
    static const Vec ZeroVector;
    bool operator==(const Vec& B)const{return X==B.X&&Y==B.Y&&Z==B.Z;}
    Vec& operator+=(const Vec& B){X+=B.X;Y+=B.Y;Z+=B.Z;return *this;}
};
const Vec Vec::ZeroVector{};
struct Climate {std::vector<int>& Order;void OverrideClock(float C){assert(C==12);Order.push_back(1);}};
struct Exposure {std::vector<int>& Order;void RequestSeed(){Order.push_back(2);}};
int main(){
    BridgePresentation::TCameraPose<Vec> Owner;
    std::mt19937 Rng(17);
    Vec Eye{},Forward{};
    int Frames=0;
    for(int i=0;i<100000;++i){
        Vec V{int(Rng()%101)-50,int(Rng()%101)-50,int(Rng()%101)-50};
        Vec F{int(Rng()%101)-50,int(Rng()%101)-50,int(Rng()%101)-50};
        switch(Rng()%8){
        case 0:Owner.SetPosition(V);Eye=V;break;
        case 1:Owner.AddPosition(V);Eye+=V;break;
        case 2:Owner.SetForward(F);Forward=F;break;
        case 3:Owner.SetPose(V,F);Eye=V;Forward=F;break;
        case 4:{bool New=(Rng()%2)==1;Owner.RecordSample(New);Frames+=New;break;}
        case 5:Owner.ResetFrames();Frames=0;break;
        case 6:Owner.ResetPose();Eye=Forward=Vec::ZeroVector;break;
        case 7:{
            std::vector<int> Order;
            Owner.ApplyShot(V,F,[&]{assert(Owner.Position()==Eye&&Owner.Forward()==Forward&&Owner.Frames()==Frames);Order.push_back(1);},
                [&]{assert(Owner.Position()==V&&Owner.Forward()==F&&Owner.Frames()==Frames);Order.push_back(2);});
            Eye=V;Forward=F;if(Frames==0)++Frames;
            assert((Order==std::vector<int>{1,2}));
            break;}
        }
        assert(Owner.Position()==Eye&&Owner.Forward()==Forward&&Owner.Frames()==Frames);
    }
    std::vector<int> Order; Climate C{Order};Exposure E{Order};
    BridgePresentation::ResetShotEnvironment(12,C,E,[&]{Order.push_back(3);},[&]{Order.push_back(4);});
    assert((Order==std::vector<int>{1,2,3,4}));
}
"""
class CameraPoseOwnerTests(unittest.TestCase):
    def test_actual_owner(self):
        compiler=os.environ.get("CXX") or shutil.which("c++")
        if not compiler:self.skipTest("C++ compiler not installed")
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)
            (root/"h.cpp").write_text(HARNESS)
            cmd=[compiler,"-std=c++17","-Wall","-Wextra","-Werror","-pedantic","-I",str(SOURCE),str(root/"h.cpp"),"-o",str(root/"h")]
            result=subprocess.run(cmd,capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            subprocess.run([str(root/"h")],check=True)
    def test_actual_viewer_migration(self):
        for name in ("BridgeViewer.cpp","BridgeViewer.h","BridgeApiLights.cpp","BridgeDynamic.cpp","BridgeEnvironment.cpp","BridgeMesher.cpp","BridgeOfflineClipmap.cpp","BridgeUdwWeather.cpp","BridgeViewerInput.cpp","BridgeWeatherProbe.cpp"):
            text=(SOURCE/name).read_text().replace("Frame.CameraPositionMC","")
            self.assertNotRegex(text,r"\b(CameraPositionMC|CameraForwardMC|CameraFrames)\b",name)
        viewer=(SOURCE/"BridgeViewer.cpp").read_text()
        self.assertEqual(viewer.count("CameraPose.ResetFrames();"),2)
        self.assertEqual(viewer.count("CameraPose.ResetPose();"),2)
        self.assertEqual(viewer.count("CameraPose.RecordSample(bNewSample);"),1)
if __name__=="__main__":unittest.main()
