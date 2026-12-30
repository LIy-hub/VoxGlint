"""Source-bound portable file/close owner with failure injection."""
import pathlib, shutil, subprocess, tempfile, unittest
S=pathlib.Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
CPP=r'''
#include "BridgeOutboundTail.h"
#include <cassert>
#include <vector>
#include <random>
struct Buf{
 std::vector<unsigned char> V;
 bool IsEmpty()const{return V.empty();}
 int Num()const{return int(V.size());}
 const unsigned char* GetData()const{return V.data();}
 void Reset(){V.clear();}
};
void check_frame_boundaries(){
 // FileDrop(scene=7, ["C:/a.zip"]) followed by an Input frame on the same
 // socket, or just the Input frame on a newly established connection.
 const Buf file{{0,0,0,16,20,0,0,0,7,1,0,8,'C',':','/','a','.','z','i','p'}};
 std::vector<unsigned char> input(73);
 input[3]=69; input[4]=8;
 for(bool disconnect : {false,true}){
  for(int split=0;split<file.Num();++split){
   std::vector<unsigned char> stream;
   BridgeSession::TOutboundTail<Buf> owner;
   owner.QueueFile(Buf{file});
   assert(owner.FlushFile([&](auto* p,int,int& sent){
    sent=split;stream.insert(stream.end(),p,p+sent);return true;
   },[]{return false;}));
   assert(owner.FlushFile([](auto*,int,int& sent){sent=0;return false;},[]{return true;}));
   if(disconnect){
    stream.clear();
    owner.OnDisconnect();
    owner.OnDisconnect();
   }else{
    owner.OnWorldChange();
    owner.OnWorldChange();
   }
   assert(owner.FlushFile([&](auto* p,int count,int& sent){
    sent=count;stream.insert(stream.end(),p,p+count);return true;
   },[]{return false;}));
   stream.insert(stream.end(),input.begin(),input.end());
   std::vector<unsigned char> expected;
   if(!disconnect && split>0) expected=file.V;
   expected.insert(expected.end(),input.begin(),input.end());
   assert(stream==expected && !owner.HasFileFrame() && owner.FileOffset()==0);
  }
 }
}
int main(){
 check_frame_boundaries();
 BridgeSession::TOutboundTail<Buf> a;Buf old;int off=0; bool close=false,aux=false;
 std::mt19937 r(983726);
 for(int n=0;n<100000;++n){
   switch(r()%8){
    case 0:if(old.IsEmpty()){Buf b;for(int k=0;k<1+int(r()%32);++k)b.V.push_back(static_cast<unsigned char>(r()%256));old=b;a.QueueFile(static_cast<Buf&&>(b));}break;
    case 1:if(off==0)old.Reset();a.OnWorldChange();break;
    case 7:old.Reset();off=0;close=false;aux=false;a.OnDisconnect();break;
    case 2:close=r()%2;a.SetCloseSent(close);break;
    case 3:aux=true;a.MarkAuxClose();break;
    case 4:aux=false;a.ClearAuxClose();break;
    default:{
      bool blocked=r()%2,ok=r()%3;int w=old.IsEmpty()?0:int(r()%(old.Num()-off+1));int writes=0,blocks=0;
      bool exp=true;
      if(!old.IsEmpty()){if(ok)exp=true;else exp=blocked;}
      auto send=[&](const unsigned char* p,int len,int& sent){++writes;assert(len==old.Num()-off);for(int i=0;i<len;++i)assert(p[i]==old.V[off+i]);sent=w;return ok;};
      assert(a.FlushFile(send,[&]{++blocks;return blocked;})==exp);
      assert(writes==!old.IsEmpty());assert(blocks==(!old.IsEmpty()&&!ok));
      if(!old.IsEmpty()&&ok){off+=w;if(off==old.Num()){off=0;old.Reset();}}break;
    }
   }
   assert(a.FileOffset()==off&&a.FileFrame().V==old.V&&a.HasFileFrame()==!old.IsEmpty());
   assert(a.IsCloseSent()==close&&a.HasAuxClose()==aux);
 }
}
'''
class Tail(unittest.TestCase):
 def test_actual_owner(self):
  with tempfile.TemporaryDirectory() as t:
   p=pathlib.Path(t)/"t.cpp";p.write_text(CPP)
   msvc=shutil.which("cl.exe") and not shutil.which("g++")
   for opt in (("/Od","/O2") if msvc else ("-O0","-O2")):
    exe=p.with_suffix(".exe" if msvc else ".out")
    compiler=(["cl.exe","/nologo","/std:c++17","/EHsc","/W4","/WX",opt,"/I"+str(S),str(p),"/Fe:"+str(exe)]
              if msvc else ["g++","-std=c++17","-Wall","-Wextra","-Werror",opt,"-I",str(S),str(p),"-o",str(exe)])
    subprocess.run(compiler,check=True,cwd=t)
    subprocess.run([str(exe)],check=True)
 def test_source_phases(self):
  v,h,a,i=((S/name).read_text(encoding="utf-8") for name in ("BridgeViewer.cpp","BridgeViewer.h","BridgeAuxChannel.cpp","BridgeViewerInput.cpp"))
  for old in ("bool bCloseSent","bool bAuxClosePending","FileDropOffset","TArray<uint8> FileDropBytes"):self.assertNotIn(old,h)
  self.assertIn("OutboundTail.OnWorldChange();",v.split("bool ABridgeViewer::ApplyWorld(",1)[1].split("\n}",1)[0])
  self.assertIn("OutboundTail.OnDisconnect();",v.split("void ABridgeViewer::Disconnect()",1)[1].split("\n}",1)[0])
  self.assertIn("if (!AuxOutbound.AdoptPartialClose(Partial)) return false;\n            OutboundTail.MarkAuxClose();",a)
  self.assertIn("OutboundTail.SetCloseSent(true);\n        ResetAuxOutbound();",a)
  self.assertIn("FinishFrame(OutboundTail.FileFrame(), OutboundTail.FileOffset())",a)
  self.assertIn("TerrainLeaseBook.AbandonEncodedPrefix();",i)
  self.assertIn("OutboundTail.FlushFile(",i)
if __name__=="__main__":unittest.main()
