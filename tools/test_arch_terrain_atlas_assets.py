"""Actual reflected atlas asset owner with recorded texture-release stubs."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
from test_arch_near_terrain_queue import CORE as NEAR_CORE

ROOT=Path(__file__).resolve().parents[1]
SOURCE=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
CORE=NEAR_CORE.replace("#include <cassert>","#include <cassert>\n#include <string>\n#include <cstring>")
CORE=CORE.replace("using uint8=uint8_t;", """#define USTRUCT(...)
#define UPROPERTY(...)
#define GENERATED_BODY()
using uint8=uint8_t;""")
CORE=CORE.replace("struct FIntVector", "struct FIntPoint{int X=0,Y=0;static const FIntPoint ZeroValue;};\ninline const FIntPoint FIntPoint::ZeroValue{};\nstruct FIntRect {int X,Y;};\nstruct FIntVector")
CORE=CORE.replace(" void Reset(){V.clear();}"," void Reset(){V.clear();}\n void Empty(){V.clear();}")
CORE=CORE.replace("return std::min(A,B);}", "return std::min(A,B);} template<class T> static T Max(T A,T B){return std::max(A,B);}")
CORE+=r"""
template<class T> struct TObjectPtr{
 T* P=nullptr;TObjectPtr()=default;TObjectPtr(T* In):P(In){}
 TObjectPtr& operator=(T* In){P=In;return *this;}
 T* Get()const{return P;}
 T* operator->()const{return P;}
 explicit operator bool()const{return P!=nullptr;}
};
class FString{
 std::string S;
public:
 FString()=default;FString(const char* In):S(In){}
 bool IsEmpty()const{return S.empty();}
 void Reset(){S.clear();}
 bool operator==(const FString& B)const{return S==B.S;}
};
inline std::vector<std::string> Releases;
constexpr int32 INDEX_NONE=-1;
constexpr int NAME_None=0,RF_Transient=0,PF_B8G8R8A8=1,TA_Clamp=0,LOCK_READ_WRITE=1;
inline int GetTransientPackage(){return 0;}
template<class T> T* NewObject(int,int,int){return new T();}
struct FMemory {static void Memcpy(void* D,const void* S,int64 N){std::memcpy(D,S,N);}};

"""
WIRE=r"""
#pragma once
#include "CoreMinimal.h"
namespace BridgeWire {
enum class ETerrainAtlas:uint8 { Albedo,Normal,Pbr,Count };
constexpr int32 MaxAtlasEdge=16384,MaxAtlasMips=15,AtlasRowsHeaderBytes=12,AtlasPacketBytes=256*1024;
enum class EAtlasCacheStatus:uint8 {None,Rejected,Ready,Preparing};
struct FReader {
 uint32 Scene=0; const uint8* Data=nullptr;
 int32 U16(){int32 V=(int32(Data[0])<<8)|Data[1];Data+=2;return V;}
};
inline bool DecodeAtlasSpriteBounds(FReader Reader,int32 Size,uint32 Scene,FIntPoint& OutSize,
 int32& OutMips,TArray<FIntRect>& OutBounds){
 if(Reader.Scene!=Scene||Size!=8)return false;
 OutSize={8,16};OutMips=2;OutBounds.Add({4,8});return true;
}
}
"""
TEXTURE=r"""
#pragma once
#include "CoreMinimal.h"
class FByteBulkData {
public:
 std::vector<uint8> Bytes;bool Locked=false;
 void* Lock(int){assert(!Locked);Locked=true;return Bytes.data();}
 void* Realloc(int64 N){assert(Locked);Bytes.resize(N);return Bytes.data();}
 void Unlock(){assert(Locked);Locked=false;}
};
struct FTexture2DMipMap {
 FByteBulkData BulkData;
 FTexture2DMipMap(int32,int32,int32){}
};
struct FMips {
 std::vector<std::unique_ptr<FTexture2DMipMap>> Data;
 void Add(FTexture2DMipMap* M){Data.emplace_back(M);}
 FTexture2DMipMap& operator[](int32 I){return *Data.at(I);}
};
struct FTexturePlatformData {
 int32 SizeX=0,SizeY=0,PixelFormat=0; FMips Mips;
 void SetNumSlices(int32){}
};
class UTexture2D {
 std::unique_ptr<FTexturePlatformData> Data;
public:
 std::string Name;explicit UTexture2D(const char* N=""):Name(N){}
 bool bNotOfflineProcessed=false,NeverStream=false,SRGB=false;int AddressX=0,AddressY=0;
 FTexturePlatformData* GetPlatformData(){return Data.get();}
 void SetPlatformData(FTexturePlatformData* P){Data.reset(P);}
 int32 GetSizeX()const{return Data->SizeX;}
 int32 GetSizeY()const{return Data->SizeY;}
 void ReleaseResource(){Releases.push_back(Name);}
};
"""
HARNESS=r"""
#include "BridgeTerrainAtlasAssets.h"
#include "Engine/Texture2D.h"
#include "BridgeAtlasCache.h"
#include "BridgeAtlasInstallState.h"
void Expect(std::initializer_list<std::string> E){assert(Releases==std::vector<std::string>(E));Releases.clear();}
std::vector<uint8> Packet(int Mip,int W,int H,int First,int Rows,int Mips=2){
 std::vector<uint8> V;
 for(int U:{Mip,Mips,W,H,First,Rows}){V.push_back(uint8(U>>8));V.push_back(uint8(U));}
 V.resize(12+W*Rows*4,0x5a);return V;
}
using ER=FBridgeTerrainAtlasAssets::ERowResult;
ER Apply(FBridgeTerrainAtlasAssets& A,int i,const std::vector<uint8>& V){
 return A.ApplyRows(BridgeWire::ETerrainAtlas(i),{0,V.data()},int32(V.size()),384,[]{});
}
UTexture2D* Complete(FBridgeTerrainAtlasAssets& A,int i,const char* Name){
 assert(Apply(A,i,Packet(0,4,4,0,4))==ER::Partial);
 assert(Apply(A,i,Packet(1,2,2,0,2))==ER::Complete);
 auto* T=A.Texture(i);T->Name=Name;return T;
}
int main(){
 FBridgeTerrainAtlasAssets A;
 UTexture2D Bounds("bounds");
 assert(!A.AllComplete()&&!A.HasBounds()&&!A.HasOffer()&&!A.IsDiskInUse());
 assert(A.MatchesReusableOffer()); // baseline empty == empty
 A.SetOffer("key+checksum");
 assert(A.HasOffer()&&!A.MatchesReusableOffer());
 auto* T0=Complete(A,0,"old0");auto* T1=Complete(A,1,"old1");
 assert(!A.AllComplete());
 auto* T2=Complete(A,2,"old2");
 assert(A.AllComplete());
 A.SaveReusableForOffer();assert(A.MatchesReusableOffer());
 // Shared current/reusable set survives ReleaseReusable without a release
 // command for identically aliased texture slots.
 A.ReleaseReusable();Expect({});
 assert(A.AllComplete()&&!A.MatchesReusableOffer());
 A.SaveReusableForOffer();
 // Clear current scene binds, retain cached complete set. Cached pixels do
 // not imply bounds or scene/material state survive.
 A.SetBoundsTexture(&Bounds);
 assert(A.DecodeBounds({7},8,7)&&A.HasBounds());
 A.MarkDiskInUse();A.SetStaging(true);
 A.ClearOfferIdentity();A.ClearOfferFlags();A.ClearCurrent();
 assert(!A.HasOffer()&&!A.IsDiskInUse()&&!A.IsStaging()&&!A.AllComplete()&&!A.Texture(0));
 A.ClearBoundsTextureAndSprites();assert(!A.GetBoundsTexture()&&A.GetSpriteBounds().IsEmpty()&&A.HasBounds());
 A.ClearBoundsDimensions();assert(!A.HasBounds()&&A.GetBoundsSize().X==0);
 Expect({});
 A.SetOffer("key+checksum");assert(A.MatchesReusableOffer());
 A.RestoreReusable();
 assert(A.AllComplete()&&A.Texture(0)==T0&&A.Texture(1)==T1&&A.Texture(2)==T2);
 assert(!A.GetBoundsTexture()&&!A.HasBounds());
 // When only some textures alias current bindings, release old nonaliases
 // but not current assets. Cached source disappears after release.
 A.ClearCurrent();
 T0=Complete(A,0,"new0");auto* New1=Complete(A,1,"new1");T2=Complete(A,2,"new2");
 A.ReleaseReusable();Expect({"old0","old1","old2"});
 assert(A.AllComplete()&&A.Texture(0)==T0&&A.Texture(1)==New1&&A.Texture(2)==T2&&!A.MatchesReusableOffer());
 A.ReleaseReusable();Expect({});
 A.SaveReusableForOffer();
 A.SetOffer("different");
 assert(!A.MatchesReusableOffer());
 A.ClearCurrent();
 A.ReleaseReusable();Expect({"new0","new1","new2"});
 assert(!A.AllComplete()&&!A.Texture(0));
 // bounds decoder failure leaves no state; existing parser remains authoritative.
 assert(!A.DecodeBounds({9},8,8)&&!A.HasBounds());
 assert(!A.DecodeBounds({8},7,8)&&!A.HasBounds());
 assert(A.DecodeBounds({8},8,8)&&A.GetBoundsMips()==2&&A.GetSpriteBounds().Num()==1);
 // Actual row packet: partial results, bad dimensions/order, and staging clear.
 FBridgeTerrainAtlasAssets B;
 assert(Apply(B,1,Packet(0,4,4,0,2))==ER::Invalid);
 assert(Apply(B,0,Packet(0,4,4,1,2))==ER::Invalid);
 assert(Apply(B,0,Packet(0,4,4,0,2))==ER::Partial);
 assert(B.Read(0).NextRow==2&&B.Read(0).NextMip==0);
 assert(Apply(B,0,Packet(0,2,4,2,2))==ER::Invalid);
 assert(Apply(B,0,Packet(0,4,4,2,2))==ER::Partial);
 assert(B.Read(0).NextMip==1&&B.Read(0).NextRow==0);
 assert(Apply(B,0,Packet(1,2,2,0,2))==ER::Complete);
 assert(B.Texture(0)->SRGB);
 B.SetStaging(true);
 auto Bad=Packet(0,4,4,0,1,0);
 assert(Apply(B,0,Bad)==ER::Invalid&&!B.IsStaging()&&!B.Texture(0));
 int Rejects=0; auto First=Packet(0,4,4,0,2);
 assert(B.ApplyRows(BridgeWire::ETerrainAtlas::Albedo,{0,First.data()},int32(First.size()),384,[&]{assert(!B.Texture(0));++Rejects;})==ER::Partial);
 assert(Rejects==1);
 // Actual disk copy with deliberately failed read: unlock, no logical advance.
 FBridgeTerrainAtlasAssets C;FBridgeAtlasFile File;FBridgeAtlasInstallCursor Cursor;
 int32 Budget=1;bool DidWork=false;File.Fail=true;
 assert(!C.CopyDiskRows(File,Cursor,Budget,DidWork));
 assert(!DidWork&&Budget==1&&Cursor.GetOffset()==0&&File.Calls==1);
 assert(!C.Texture(0)->GetPlatformData()->Mips[0].BulkData.Locked);
 C.ClearCurrent();Cursor.Reset();File.Fail=false;
 while(!Cursor.IsComplete()){
   Budget=17;DidWork=false;
   assert(C.CopyDiskRows(File,Cursor,Budget,DidWork)&&DidWork);
 }
 assert(C.AllComplete()&&Cursor.GetOffset()==240);
 for(int I=0;I<3;++I){
   assert(C.Texture(I)->SRGB==(I==0));
   for(int M=0;M<2;++M){
     auto& P=C.Texture(I)->GetPlatformData()->Mips[M].BulkData;
     assert(!P.Locked&&P.Bytes==std::vector<uint8>((4>>M)*(4>>M)*4,0x44));
   }
 }
}
"""


class TerrainAtlasAssetsTests(unittest.TestCase):
    def test_actual_owner_reusable_alias_and_bounds_separation(self):
        compiler=os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++")
        if not compiler:self.skipTest("No portable C++ compiler")
        with tempfile.TemporaryDirectory(prefix="atlas-assets-") as t:
            d=Path(t)
            for n in ("BridgeTerrainAtlasAssets.h","BridgeTerrainAtlasAssets.cpp","BridgeTerrainAtlasUpload.cpp","BridgeAtlasInstallState.h"):shutil.copyfile(SOURCE/n,d/n)
            (d/"Engine").mkdir()
            (d/"Templates").mkdir()
            for n,v in {"CoreMinimal.h":CORE,"BridgeWire.h":WIRE,"Engine/Texture2D.h":TEXTURE,
                        "BridgeTerrainAtlasAssets.generated.h":"","harness.cpp":HARNESS,
                        "Templates/Function.h":'#pragma once\n#include "CoreMinimal.h"\n',
                        "TextureResource.h":'#pragma once\n',
                        "BridgeAtlasCache.h":'#pragma once\n#include "CoreMinimal.h"\nstruct FBridgeAtlasFile {int32 Width=4,Height=4,Mips=2; mutable int Calls=0; bool Fail=false; bool ReadNext(uint8* D,int32 N) const {++Calls;if(Fail)return false;std::memset(D,0x44,N);return true;}};\n' }.items():(d/n).write_text(v)
            r=subprocess.run([compiler,"-std=c++17","-Wall","-Wextra","-Werror","-I",str(d),
                               str(d/"BridgeTerrainAtlasAssets.cpp"),str(d/"BridgeTerrainAtlasUpload.cpp"),str(d/"harness.cpp"),"-o",str(d/"h")],
                             capture_output=True,text=True,timeout=30)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
            r=subprocess.run([str(d/"h")],capture_output=True,text=True,timeout=10)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)

    def test_reflected_asset_ownership_and_reset_order(self):
        h=(SOURCE/"BridgeViewer.h").read_text()
        oh=(SOURCE/"BridgeTerrainAtlasAssets.h").read_text()
        c=(SOURCE/"BridgeAtlasCache.cpp").read_text()
        m=(SOURCE/"BridgeMesher.cpp").read_text()
        v=(SOURCE/"BridgeViewer.cpp").read_text()
        self.assertIn("UPROPERTY()\n    FBridgeTerrainAtlasAssets AtlasAssets;",h)
        self.assertRegex(oh,r"UPROPERTY\(\)\s*TObjectPtr<UTexture2D> Texture;")
        self.assertRegex(oh,r"UPROPERTY\(\)\s*FBridgeTerrainAtlasUpload Current\[3\];")
        self.assertRegex(oh,r"UPROPERTY\(\)\s*FBridgeTerrainAtlasUpload Reusable\[3\];")
        self.assertRegex(oh,r"UPROPERTY\(Transient\)\s*TObjectPtr<UTexture2D> BoundsTexture;")
        self.assertNotRegex(h,r"\b(?:TerrainAtlases|ReusableTerrainAtlases|AtlasOfferIdentity|ReusableAtlasIdentity|AtlasBoundsTexture|AtlasBoundsMips)\b")
        def order(text,anchors):
            pos=0
            for s in anchors:pos=text.index(s,pos)+len(s)
        order(c[c.index("void ABridgeViewer::ResetAtlasOffer"):],
              ["AtlasReadOwner.Invalidate()","AtlasAssets.ClearOfferIdentity()","AtlasInstallCursor.Reset()","AtlasAssets.ClearOfferFlags()","SetAtlasReply(BridgeWire::EAtlasCacheStatus::None)"])
        u=(SOURCE/"BridgeTerrainAtlasUpload.cpp").read_text()
        order(u,["Current[Index]","IsStaging()","ClearCurrent()","SetStaging(false)",
                 "Atlas.IsComplete()","IsDiskInUse()","RejectDisk()","StartTerrainTexture","Pixels.Unlock()"])
        order(m[m.index("bool ABridgeViewer::ApplyAtlasRows"):],
              ["AtlasAssets.ApplyRows","AtlasReadOwner.Invalidate()","ReleaseReusableTerrainAtlases()",
               "SetAtlasReply(EAtlasCacheStatus::Rejected)","EResult::Invalid","EResult::Partial","FinishTerrainAtlases()"])
        self.assertNotIn("UploadSlot(",oh)
        order(m[m.index("bool ABridgeViewer::FinishTerrainAtlases"):],
              ["AtlasAssets.AllComplete()","AtlasAssets.SaveReusableForOffer()","BuildTerrainMaterials()"])
        order(c[c.index("bool ABridgeViewer::ApplyAtlasUse"):],
              ["AtlasReply.IsReadyFor(SceneState.Serial())","AtlasAssets.MarkDiskInUse()","AtlasAssets.MatchesReusableOffer()",
               "AtlasAssets.RestoreReusable()","BuildTerrainMaterials()","AtlasAssets.SetStaging(false)","FinishTerrainAtlases()"])
        order(v[v.index("void ABridgeViewer::ClearTerrain"):],
              ["ResetAtlasOffer()","AtlasAssets.ClearCurrent()","TerrainMaterials.Reset()",
               "AtlasAssets.ClearBoundsTextureAndSprites()","BridgeQuality::SetTerrainAtlasStatus","AtlasAssets.ClearBoundsDimensions()"])

if __name__=="__main__":unittest.main()
