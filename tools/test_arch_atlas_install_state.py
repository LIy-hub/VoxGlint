"""Test actual atlas install state in isolated UE-type stubs; not native atlas IO."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
SOURCE=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
CORE = r"""
#pragma once
#include <cassert>
#include <cstdint>
#define checkSlow(X) assert(X)
using int32=int32_t;
using int64=int64_t;
using uint32=uint32_t;
using uint8=uint8_t;
constexpr int32 INDEX_NONE=-1;
"""
WIRE = r"""
#pragma once
#include "CoreMinimal.h"
namespace BridgeWire {
enum class EAtlasCacheStatus : uint8 { None, Rejected, Ready, Preparing };
enum class ETerrainAtlas : uint8 { Albedo, Normal, Pbr, Count };
}
"""
HARNESS = r"""
#include "BridgeAtlasInstallState.h"
#include <algorithm>
#include <array>
#include <random>
#include <string>
#include <vector>
struct OldCursor {
 int32 Index=0,Mip=0,Row=0;
 int64 Offset=0;
 int32 AdvanceRows(int32 Rows,int32 Height,int32 Mips,int64 CopyBytes) {
  Offset+=CopyBytes;
  Row+=Rows;
  if(Row!=Height) return INDEX_NONE;
  Row=0;
  int32 NextMip=++Mip;
  if(Mip==Mips) { Mip=0; ++Index; }
  return NextMip;
 }
};
int main(int argc,char** argv) {
 FBridgeAtlasInstallCursor Cursor;
 if(argc>1) {
  std::string Mode(argv[1]);
  if(Mode=="overflow") Cursor.AdvanceRows(5,4,2,40);
  else if(Mode=="empty") Cursor.AdvanceRows(0,4,2,0);
  else if(Mode=="aftercomplete") {
    for(int i=0;i<3;i++) Cursor.AdvanceRows(1,1,1,4);
    Cursor.AdvanceRows(1,1,1,4);
  }
  return 0;
 }
 FBridgeAtlasReply Reply;
 using S=BridgeWire::EAtlasCacheStatus;
 assert(Reply.GetScene()==0&&Reply.GetStatus()==S::None&&!Reply.IsReadyFor(0));
 // Confirm the scene/status pair produces the exact five bytes
 // expected by Input offsets 63..67; status encoding remains as baseline.
 Reply.Set(0x12345678,S::Ready);
 uint32 Sc=Reply.GetScene();
 std::array<uint8,5> B{uint8(Sc>>24),uint8(Sc>>16),uint8(Sc>>8),uint8(Sc),uint8(Reply.GetStatus())};
 assert((B==std::array<uint8,5>{0x12,0x34,0x56,0x78,2}));
 assert(Reply.IsReadyFor(0x12345678)&&!Reply.IsReadyFor(0x12345679));
 Reply.Set(0x12345679,S::Preparing);
 assert(!Reply.IsReadyFor(0x12345679)&&!Reply.IsReadyFor(0x12345678));
 Reply.Set(0x12345679,S::Rejected);
 assert(!Reply.IsReadyFor(0x12345679));
 Reply.Set(0,S::None);
 assert(!Reply.IsReadyFor(0));
 std::mt19937 rng(0x4171a5);
 for(int test=0;test<150;test++) {
  int32 W=1<<(rng()%10), H=1<<(rng()%10), M=1;
  while((std::min(W,H)>>M)>0 && (rng()%2)) ++M;
  OldCursor Old;
  Cursor.Reset();
  std::array<int32,3> NextMips{};
  int64 Total=0;
  while(!Cursor.IsComplete()) {
   int32 Width=W>>Old.Mip, Height=H>>Old.Mip;
   int64 Pitch=int64(Width)*4;
   int32 Budget=int32(rng()%10001)+1;
   int32 Rows=std::min(Height-Old.Row,std::max(1,int32(Budget/Pitch)));
   int32 IndexBefore=Old.Index;
   assert(Cursor.GetIndex()==Old.Index&&Cursor.GetMip()==Old.Mip&&Cursor.GetRow()==Old.Row);
   // Failed read before cursor update must leave old state; caller keeps
   // actual Reset and resource destruction in its explicit error branch.
   if(rng()%100==0) {
     assert(Cursor.GetOffset()==Old.Offset);
   }
   int64 Bytes=Pitch*Rows;
   int32 A=Cursor.AdvanceRows(Rows,Height,M,Bytes);
   int32 BNext=Old.AdvanceRows(Rows,Height,M,Bytes);
   assert(A==BNext);
   if(A!=INDEX_NONE) NextMips[IndexBefore]=A;
   assert(Cursor.GetIndex()==Old.Index&&Cursor.GetMip()==Old.Mip&&Cursor.GetRow()==Old.Row&&Cursor.GetOffset()==Old.Offset);
  }
  for(int32 mip=0;mip<M;mip++) Total+=int64(W>>mip)*(H>>mip)*4*3;
  assert(Cursor.GetOffset()==Total);
  assert((NextMips==std::array<int32,3>{M,M,M}));
  assert(Cursor.GetRow()==0&&Cursor.GetMip()==0);
 }
 // Discard partial installation and restart from the exact old cursor zero.
 Cursor.Reset();
 Cursor.AdvanceRows(1,4,2,16);
 assert(Cursor.GetRow()==1&&Cursor.GetOffset()==16);
 Cursor.Reset();
 assert(!Cursor.IsComplete()&&Cursor.GetIndex()==0&&Cursor.GetMip()==0&&Cursor.GetRow()==0&&Cursor.GetOffset()==0);
}
"""

class AtlasStateTests(unittest.TestCase):
    def test_actual_header_and_old_cursor_differential(self):
        compiler=os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("No portable C++ compiler")
        with tempfile.TemporaryDirectory(prefix="vox-atlas-state-") as temp:
            d=Path(temp)
            shutil.copyfile(SOURCE/"BridgeAtlasInstallState.h",d/"BridgeAtlasInstallState.h")
            (d/"CoreMinimal.h").write_text(CORE)
            (d/"BridgeWire.h").write_text(WIRE)
            (d/"harness.cpp").write_text(HARNESS)
            cmd=[compiler,"-std=c++17","-Wall","-Wextra","-Werror",str(d/"harness.cpp"),"-o",str(d/"h")]
            build=subprocess.run(cmd,capture_output=True,text=True,timeout=30)
            self.assertEqual(build.returncode,0,build.stdout+build.stderr)
            r=subprocess.run([str(d/"h")],capture_output=True,text=True,timeout=15)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
            for mode in ("overflow","empty","aftercomplete"):
                bad=subprocess.run([str(d/"h"),mode],cwd=d,capture_output=True,text=True,timeout=15)
                self.assertNotEqual(bad.returncode,0,mode)

    def test_writes_remain_at_existing_observation_points(self):
        cpp=(SOURCE/"BridgeAtlasCache.cpp").read_text()
        header=(SOURCE/"BridgeViewer.h").read_text()
        wire=(SOURCE/"BridgeViewerInput.cpp").read_text()
        self.assertNotRegex(header,r"\b(?:AtlasCacheIndex|AtlasCacheMip|AtlasCacheRow|AtlasCacheOffset|AtlasReplyScene|AtlasReplyStatus)\b")
        start=cpp.index("bool ABridgeViewer::PollAtlasCache()")
        end=cpp.index("bool ABridgeViewer::ApplyAtlasUse")
        body=cpp[start:end]
        upload=(SOURCE/"BridgeTerrainAtlasUpload.cpp").read_text()
        up=upload[upload.index("bool FBridgeTerrainAtlasAssets::CopyDiskRows"):]
        owner_anchors=["File.ReadNext","Pixels.Unlock();","return false;","Pixels.Unlock();",
                       "bDidWork = true;","Budget -= int32(CopyBytes);","Cursor.AdvanceRows(Rows, HeightPx, File.Mips, CopyBytes)",
                       "Atlas.NextMip = CompletedNextMip;"]
        pos=0
        for a in owner_anchors:pos=up.index(a,pos)+len(a)
        anchors=["AtlasAssets.CopyDiskRows","AtlasReadOwner.ClosePrepared();","AtlasAssets.ClearCurrent()",
                 "AtlasInstallCursor.Reset();", "AtlasAssets.SetStaging(false);",
                 "SetAtlasReply(EAtlasCacheStatus::Rejected);", "return true;", "if (AtlasInstallCursor.IsComplete())",
                 "AtlasReadOwner.ClosePrepared()", "SetAtlasReply(EAtlasCacheStatus::Ready);"]
        pos=0
        for a in anchors: pos=body.index(a,pos)+len(a)
        self.assertIn("AtlasReply.Set(SceneState.Serial(), Status);\n    InputState.MarkDirty();",cpp)
        self.assertIn("WriteBigEndian(FrameBytes + 63, AtlasReply.GetScene());",wire)
        self.assertIn("FrameBytes[67] = uint8(AtlasReply.GetStatus());",wire)
        self.assertIn("!AtlasReply.IsReadyFor(SceneState.Serial()) || AtlasAssets.IsDiskInUse()",cpp)
        self.assertEqual(upload.count("Cursor.AdvanceRows("),1)

if __name__=="__main__":
    unittest.main()
