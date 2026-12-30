"""Compile actual extracted effect methods against deterministic component stubs."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
from test_arch_near_terrain_queue import CORE as NEAR_CORE

ROOT=Path(__file__).resolve().parents[1]
SOURCE=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
CORE=NEAR_CORE.replace("#include <cassert>","#include <cassert>\n#include <cmath>\n#include <cfloat>\n#include <string>\n#include <cstring>")
CORE=CORE.replace("using uint8=uint8_t;", """#define USTRUCT(...)
#define UPROPERTY(...)
#define GENERATED_BODY()
#define TEXT(X) X
#define UE_LOG(Cat, Level, Format, ...) UseArgs(Format,__VA_ARGS__)
#define UE_CLOG(Cond, Cat, Level, Format, ...) UseArgs(Cond,Format,__VA_ARGS__)
using uint8=uint8_t;using uint16=uint16_t;""")
# log macros support zero args on GNU c++ via comma-swallow.
CORE=CORE.replace("UseArgs(Format,__VA_ARGS__)","UseArgs(Format, ##__VA_ARGS__)")
CORE=CORE.replace("struct FIntVector { int X=0,Y=0,Z=0;", "struct FIntPoint{int X=0,Y=0;};\nstruct FIntVector { int X=0,Y=0,Z=0; FIntVector()=default;FIntVector(int A,int B,int C):X(A),Y(B),Z(C){} std::string ToString()const{return \"block\";}")
CORE=CORE.replace("struct FMath { template<class T> static T Min(T A,T B){return std::min(A,B);} };", """
struct FMath {template<class T>static T Min(T A,T B){return std::min(A,B);}
 template<class T>static T Abs(T A){return std::abs(A);}
 template<class T>static T Clamp(T A,T B,T C){return std::clamp(A,B,C);}
 static double Sqrt(double V){return std::sqrt(V);}
};""")
CORE=CORE.replace(" void Reset(){V.clear();}"," void Reset(){V.clear();}\n void Reserve(int32 N){V.reserve(N);}\n bool IsValidIndex(int32 I)const{return I>=0&&I<Num();}\n void Append(std::initializer_list<T> I){V.insert(V.end(),I.begin(),I.end());}\n template<class... Args>void Emplace(Args&&... A){V.emplace_back(std::forward<Args>(A)...);}")
CORE=CORE.replace(" bool Contains(const K& Key)const{return Find(Key)!=nullptr;}", " bool Contains(const K& Key)const{return Find(Key)!=nullptr;}\n V& FindOrAdd(const K& Key){if(auto P=Find(Key))return *P;Items.push_back({Key,{}});return Items.back().Value;}")
CORE+=r"""
inline const char* operator*(const std::string& S){return S.c_str();}
constexpr uint32 MAX_uint32=UINT32_MAX;
constexpr int NAME_None=0;
enum {PF_B8G8R8A8,TF_Nearest,TA_Wrap};
template<class... T> void UseArgs(T&&... A){((void)A,...);}
template<class T> struct TObjectPtr{
 T* P=nullptr;TObjectPtr()=default;TObjectPtr(T* In):P(In){}
 TObjectPtr& operator=(T* In){P=In;return *this;}
 T* Get()const{return P;}T* operator->()const{return P;}
 operator T*()const{return P;} explicit operator bool()const{return P!=nullptr;}
};
template<class T>struct TConstArrayView64{
 const T* Data;int64 Count;
 TConstArrayView64(const T* D,int64 N):Data(D),Count(N){}
};
struct FVector {
 double X,Y,Z;FVector()=default;FVector(double A,double B,double C):X(A),Y(B),Z(C){}
 FVector operator+(FVector V)const{return {X+V.X,Y+V.Y,Z+V.Z};}
 FVector operator-(FVector V)const{return {X-V.X,Y-V.Y,Z-V.Z};}
 FVector operator*(double S)const{return {X*S,Y*S,Z*S};}
 FVector operator/(double S)const{return {X/S,Y/S,Z/S};}
 FVector& operator+=(FVector V){*this=*this+V;return *this;}
 double SizeSquared()const{return X*X+Y*Y+Z*Z;}
 double Size()const{return std::sqrt(SizeSquared());}
 FVector GetSafeNormal()const{auto S=Size();return S>0?*this/S:ZeroVector;}
 bool IsNearlyZero()const{return SizeSquared()<1e-12;}
 static FVector CrossProduct(FVector A,FVector B){return {A.Y*B.Z-A.Z*B.Y,A.Z*B.X-A.X*B.Z,A.X*B.Y-A.Y*B.X};}
 static double DistSquared(FVector A,FVector B){return (A-B).SizeSquared();}
 static const FVector ZeroVector,UpVector;
};
inline const FVector FVector::ZeroVector{0,0,0};
inline const FVector FVector::UpVector{0,0,1};
struct FVector2D{double X,Y;FVector2D(double A,double B):X(A),Y(B){}};
struct FVector3f{float X=0,Y=0,Z=0;bool ContainsNaN()const{return !std::isfinite(X)||!std::isfinite(Y)||!std::isfinite(Z);}};
struct FColor{uint8 R,G,B,A;FColor(uint8 r,uint8 g,uint8 b):R(r),G(g),B(b),A(255){}};
struct FLinearColor{float R,G,B,A;FLinearColor(float r,float g,float b,float a):R(r),G(g),B(b),A(a){}};
inline std::vector<std::string> Events;
inline void Event(std::string E){Events.push_back(std::move(E));}
class USceneComponent{};
class AActor{USceneComponent Root;public:USceneComponent* GetRootComponent(){return &Root;}};
template<class T> T* NewObject(AActor*){return new T();}
template<class T> T* LoadObject(void*,const char*){Event("load");static T Object;return &Object;}
enum class ECollisionEnabled {NoCollision};
"""
WIRE=r"""
#pragma once
#include "CoreMinimal.h"
namespace BridgeWire{
constexpr int32 CrackStages=10,CrackTextureEdge=16,CrackTextureBytes=16*16*4,CrackVertexBytes=20,
 MaxCrackVertices=8192,BeaconBeamHeaderBytes=18,BeaconSegmentBytes=6,BeaconTailBlocks=2048,MaxBlockCoordinate=32000000;
constexpr uint8 ClearCrackStage=255;
constexpr double BlockSize=100;
inline FVector ToUnreal(double X,double Y,double Z){return {X,Y,Z};}
inline FVector ToUnreal(FIntVector B){return ToUnreal(B.X,B.Y,B.Z);}
struct FReader{
 const uint8* Data;
 uint8 Byte(){return *Data++;}
 uint16 U16(){uint16 V=(uint16(Data[0])<<8)|Data[1];Data+=2;return V;}
 uint32 U32(){uint32 V=uint32(Data[0])<<24|uint32(Data[1])<<16|uint32(Data[2])<<8|Data[3];Data+=4;return V;}
 int32 I32(){return int32(U32());}
 float Float(){uint32 V=U32();float F;std::memcpy(&F,&V,4);return F;}
};
}
"""
SHM=r"""
#pragma once
#include "CoreMinimal.h"
namespace BridgeShm{
constexpr uint32 FlagGuiOpen=1<<2,FlagHasBlockHit=1<<8;constexpr uint16 MaxSelectionEdges=256;
struct FMcToUeState{uint32 WorldSerial=0,Flags=0,SelectionRevision=0;int32 HitBlockX=0,HitBlockY=0,HitBlockZ=0;};
struct FSelectionEdge{FVector3f Start,End;};
struct FSelectionOutline{uint32 Revision=0;uint16 EdgeCount=0;FSelectionEdge Edges[MaxSelectionEdges];};
struct FControlShmClient{FSelectionOutline Source;void PollSelectionOutline(FSelectionOutline& O,uint64& S){O=Source;++S;Event("poll");}};
}
"""
TEXTURE=r"""
#pragma once
#include "CoreMinimal.h"
class UTexture2D{
public:
 bool SRGB=false;int Filter=0,AddressX=0,AddressY=0;
 static UTexture2D* CreateTransient(int,int,int,int,TConstArrayView64<uint8>){Event("texture:new");return new UTexture2D;}
 void UpdateResource(){Event("texture:update");}
};
"""
MATERIAL=r"""
#pragma once
#include "CoreMinimal.h"
class UTexture2D;
class UMaterialInterface{};
class UMaterialInstanceDynamic:public UMaterialInterface{
public:
 static UMaterialInstanceDynamic* Create(UMaterialInterface*,AActor*){Event("material:new");return new UMaterialInstanceDynamic;}
 void SetTextureParameterValue(const char*,UTexture2D*){Event("material:bind");}
 void SetScalarParameterValue(const char*,float){Event("material:scalar");}
};
"""
MESH=r"""
#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialInstanceDynamic.h"
class UProceduralMeshComponent{
 static int Next; std::string Name;
 bool Visible=false;int Sections=0;
public:
 bool bCastDynamicShadow,bAffectDynamicIndirectLighting,bAffectDistanceFieldLighting,bReceivesDecals,
 bVisibleInRayTracing,bVisibleInReflectionCaptures,bVisibleInRealTimeSkyCaptures,bNeverDistanceCull,bAllowCullDistanceVolume;
 UProceduralMeshComponent():Name("mesh"+std::to_string(++Next)){Event(Name+":new");}
 void SetupAttachment(USceneComponent*){Event(Name+":attach");}
 void SetRelativeLocation(FVector){Event(Name+":position");}
 void SetCollisionEnabled(ECollisionEnabled){}
 void SetCastShadow(bool){}
 void SetVisibleInRayTracing(bool){}
 void SetReceivesDecals(bool){}
 void SetTranslucentSortPriority(int){}
 void SetMaterial(int,UMaterialInterface*){Event(Name+":bind");}
 void SetVisibility(bool V){Visible=V;Event(Name+(V?":show":":hide"));}
 bool IsVisible()const{return Visible;}
 void RegisterComponent(){Event(Name+":register");}
 void DestroyComponent(){Event(Name+":destroy");delete this;}
 int GetNumSections()const{return Sections;}
 void CreateMeshSection(int N,const TArray<FVector>&,const TArray<int>&,TArray<FVector>,
  const TArray<FVector2D>&,const TArray<FVector2D>&,TArray<FVector2D>,TArray<FVector2D>,
  const TArray<FColor>&,TArray<int>,bool){Sections=std::max(Sections,N+1);Event(Name+":create:"+std::to_string(N));}
 void CreateMeshSection_LinearColor(int N,const TArray<FVector>&,const TArray<int>&,const TArray<FVector>&,
  const TArray<FVector2D>&,const TArray<FLinearColor>&,TArray<int>,bool){Sections=std::max(Sections,N+1);Event(Name+":create:"+std::to_string(N));}
 void UpdateMeshSection_LinearColor(int N,const TArray<FVector>&,const TArray<FVector>&,const TArray<FVector2D>&,
  const TArray<FLinearColor>&,TArray<int>){Event(Name+":update:"+std::to_string(N));}
};
inline int UProceduralMeshComponent::Next=0;
"""
HARNESS=r"""
#include "BridgeSceneEffects.h"
#include "ProceduralMeshComponent.h"
using namespace BridgeWire;
using B=std::vector<uint8>;
void U32(B& b,uint32 V){for(int i=3;i>=0;i--)b.push_back(uint8(V>>(i*8)));}
void U16(B& b,uint16 V){b.push_back(uint8(V>>8));b.push_back(uint8(V));}
void Float(B& b,float F){uint32 V;std::memcpy(&V,&F,4);U32(b,V);}
B Beam(uint32 Scene,int Count,int Y=10){B b;for(int V:{int(Scene),17,Y,33})U32(b,V);U16(b,Count);
 if(Count){U16(b,20);U32(b,0xabcdef);}return b;}
B Crack(uint32 Scene,int Source,uint8 Stage,int X=17){B b;for(int V:{int(Scene),Source,X,10,33})U32(b,V);b.push_back(Stage);
 if(Stage==ClearCrackStage)return b;
 U32(b,4);for(auto XYZ:std::vector<FVector>{{0,0,0},{1,0,0},{1,1,0},{0,1,0}}){
 Float(b,XYZ.X);Float(b,XYZ.Y);Float(b,XYZ.Z);Float(b,0);Float(b,0);}
 return b;}
void Expect(std::initializer_list<std::string> E){assert(Events==std::vector<std::string>(E));Events.clear();}
int main(){
 FBridgeSceneEffects E;AActor A;FBridgeSceneEffects::FInput I{A,7,0,64,false};
 auto beam=[&](B bytes){return E.ApplyBeaconBeam(I,{bytes.data()},int32(bytes.size()));};
 auto crack=[&](B bytes){return E.ApplyCrackUpdate(I,{bytes.data()},int32(bytes.size()));};
 assert(beam(Beam(6,1)));Expect({});
 assert(!beam(Beam(7,1,80)));Expect({});
 E.PresentBeaconBeams([](){assert(false);return 0.f;},[](const FIntVector&){assert(false);return true;});
 assert(beam(Beam(7,1)));
 Expect({"load","material:new","mesh1:new","mesh1:attach","mesh1:position","mesh1:hide","mesh1:bind","mesh1:bind","mesh1:register","mesh1:create:0","mesh1:create:1"});
 E.PresentBeaconBeams([](){return 1.f;},[](const FIntVector& S){assert(S.X==1&&S.Y==0&&S.Z==2);return true;});
 Expect({"material:scalar","mesh1:show"});
 assert(beam(Beam(7,1)));Expect({"mesh1:create:0","mesh1:create:1"});
 E.ResetBeaconBeams();Expect({"mesh1:destroy"});
 // Beacon material intentionally remains cached across scene reset in A.
 assert(beam(Beam(7,1)));Expect({"mesh2:new","mesh2:attach","mesh2:position","mesh2:hide","mesh2:bind","mesh2:bind","mesh2:register","mesh2:create:0","mesh2:create:1"});
 assert(beam(Beam(7,0)));Expect({"mesh2:destroy"});
 B Atlas;U32(Atlas,7);Atlas.resize(4+CrackStages*CrackTextureBytes,0);
 assert(E.ApplyCrackAtlas(I,{Atlas.data()},int32(Atlas.size())));
 assert(Events.size()==1+4*CrackStages);Events.clear();
 assert(!E.ApplyCrackAtlas(I,{Atlas.data()},int32(Atlas.size())));Expect({});
 assert(crack(Crack(7,10,2)));Expect({"mesh3:new","mesh3:attach","mesh3:position","mesh3:bind","mesh3:hide","mesh3:register","mesh3:bind","mesh3:create:0"});
 assert(crack(Crack(7,11,ClearCrackStage)));Expect({}); // old source cannot clear current
 E.PresentCracks([](const FIntVector& S){assert(S.X==1&&S.Z==2);return true;});Expect({"mesh3:show"});
 assert(crack(Crack(7,12,3)));Expect({"mesh3:bind","mesh3:create:0"});
 assert(crack(Crack(7,10,ClearCrackStage)));Expect({});
 assert(crack(Crack(7,12,ClearCrackStage)));Expect({"mesh3:destroy"});
 assert(crack(Crack(7,13,2)));Expect({"mesh4:new","mesh4:attach","mesh4:position","mesh4:bind","mesh4:hide","mesh4:register","mesh4:bind","mesh4:create:0"});
 E.DropBlockEffects({9,9});Expect({});E.DropBlockEffects({1,2});Expect({"mesh4:destroy"});
 BridgeShm::FMcToUeState State;State.WorldSerial=7;State.Flags=BridgeShm::FlagHasBlockHit;State.HitBlockX=17;State.HitBlockY=10;State.HitBlockZ=33;
 BridgeShm::FControlShmClient Shm;
 bool Hud=false;
 auto outline=[&]{E.DrawBlockSelectionOutline(I,State,true,[&]{return Hud;},Shm,[]{return true;},[]{return FVector(1000,1000,1000);},[](const FIntVector&){return true;});};
 outline();Expect({"load","mesh5:new","mesh5:attach","mesh5:bind","mesh5:hide","mesh5:register","mesh5:position","mesh5:create:0","mesh5:show"});
 outline();Expect({});
 Hud=true;outline();Expect({"mesh5:hide"});
 Hud=false;outline();Expect({"mesh5:position","mesh5:update:0","mesh5:show"});
 State.SelectionRevision=4;outline();Expect({"poll","mesh5:hide"});
 Shm.Source.Revision=4;Shm.Source.EdgeCount=1;Shm.Source.Edges[0].End={1,1,1};
 outline();Expect({"poll","mesh5:position","mesh5:create:0","mesh5:show"});
 outline();Expect({"poll"});
 E.ResetBlockEffects();E.ResetBlockEffects();Expect({"mesh5:destroy"});
 assert(E.ApplyCrackAtlas(I,{Atlas.data()},int32(Atlas.size())));Events.clear();
 E.ResetBlockEffects();Expect({});
}
"""


class SceneEffectsTests(unittest.TestCase):
    def test_actual_owner_packet_and_resource_lifecycle(self):
        compiler=os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++")
        if not compiler:self.skipTest("No portable C++ compiler")
        with tempfile.TemporaryDirectory(prefix="vox-effects-") as t:
            d=Path(t)
            for n in ("BridgeSceneEffects.h","BridgeSceneBlockEffects.cpp","BridgeSceneBeaconEffects.cpp"):shutil.copyfile(SOURCE/n,d/n)
            for n in ("Templates","GameFramework","Materials","Engine"):(d/n).mkdir()
            files={"CoreMinimal.h":CORE,"BridgeWire.h":WIRE,"BridgeShmProtocol.h":SHM,
                   "BridgeSceneEffects.generated.h":"","Templates/Function.h":'#pragma once\n#include "CoreMinimal.h"\n',
                   "GameFramework/Actor.h":'#pragma once\n#include "CoreMinimal.h"\n',
                   "Engine/World.h":'#pragma once\n#include "CoreMinimal.h"\n',
                   "Engine/Texture2D.h":TEXTURE,"Materials/MaterialInstanceDynamic.h":MATERIAL,
                   "ProceduralMeshComponent.h":MESH,"harness.cpp":HARNESS}
            for n,v in files.items():(d/n).write_text(v)
            r=subprocess.run([compiler,"-std=gnu++17","-Wall","-Wextra","-Werror","-I",str(d),
                              str(d/"BridgeSceneBlockEffects.cpp"),str(d/"BridgeSceneBeaconEffects.cpp"),str(d/"harness.cpp"),"-o",str(d/"h")],
                             capture_output=True,text=True,timeout=30)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
            r=subprocess.run([str(d/"h")],capture_output=True,text=True,timeout=15)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)

    def test_reflected_owner_and_no_viewer_dependency(self):
        h=(SOURCE/"BridgeViewer.h").read_text();oh=(SOURCE/"BridgeSceneEffects.h").read_text()
        self.assertIn("UPROPERTY()\n    FBridgeSceneEffects SceneEffects;",h)
        self.assertEqual(oh.count("UPROPERTY()"),6)
        for n in ("CrackMeshes","CrackMaterials","SelectionOutlineMesh","SelectionOutlineMaterial","BeaconBeams","BeaconBeamMaterial"):
            self.assertNotRegex(h,r"\b"+n+r"\b");self.assertRegex(oh,r"UPROPERTY\(\)\s*[^;]+\b"+n+r";")
        for file in ("BridgeSceneBlockEffects.cpp","BridgeSceneBeaconEffects.cpp"):
            self.assertNotIn("ABridgeViewer",(SOURCE/file).read_text())
        self.assertIn("SceneEffects.PresentCracks(HasSection)",(SOURCE/"BridgeBlockEffects.cpp").read_text())
        self.assertIn("SceneEffects.ResetBeaconBeams()", (SOURCE/"BridgeBeacon.cpp").read_text())

if __name__=="__main__":unittest.main()
