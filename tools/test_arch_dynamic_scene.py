"""Portable test of actual dynamic state and reflected owner; no UHT/UE/GPU."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
SOURCE=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
# Reuse the instrumented deterministic container shape from the prior near queue.
# This tests the actual C++ owner source, not substitute ownership operations.
from test_arch_near_terrain_queue import CORE as NEAR_CORE

CORE=NEAR_CORE.replace("#include <cassert>","#include <cassert>\n#include <cstring>\n#include <optional>\n#include <string>")
CORE=CORE.replace("using uint8=uint8_t;", "#define USTRUCT(...)\n#define UPROPERTY(...)\n#define WITH_DEV_AUTOMATION_TESTS 1\n#define GENERATED_BODY()\n#define TEXT(X) X\nusing uint8=uint8_t;")
CORE=CORE.replace(" void Reset(){V.clear();}"," void Reset(){V.clear();}\n void SetNumUninitialized(int32 N){V.resize(N);}\n void RemoveSingle(const T& X){auto I=std::find(V.begin(),V.end(),X);if(I!=V.end())V.erase(I);}")
CORE=CORE.replace(" bool Contains(const K& Key)const{return Find(Key)!=nullptr;}", " bool Contains(const K& Key)const{return Find(Key)!=nullptr;}\n V FindRef(const K& Key)const{auto P=Find(Key);return P?*P:V{};}")
CORE=CORE.replace("  V& Value(){return M.Items.at(I).Value;}","  V& Value(){return M.Items.at(I).Value;}")  # existing
# map iteration calls It.Value()-> instead of raw pointer; adapter supports that.
CORE=CORE.replace(" int32 Num()const{return int32(V.size());}", " bool IsValidIndex(int32 I)const{return I>=0&&I<Num();}\n int32 Num()const{return int32(V.size());}")
CORE+=r"""
constexpr int32 INDEX_NONE=-1;
// The water-arrival view is passed by value in a declaration only in this fixture.
template<class T> class TConstArrayView;
struct FVector {static const FVector ZeroVector;};
inline const FVector FVector::ZeroVector{};
template<class T> struct TObjectPtr {
 T* P=nullptr;
 TObjectPtr()=default;
 TObjectPtr(T* In):P(In){}
 T* Get()const{return P;} operator T*()const{return P;}
 T* operator->()const{return P;}
};
template<class T>class TOptional{
 std::optional<T> V;
public:
 explicit operator bool()const{return bool(V);}
 T& operator*(){return *V;}
 const T& operator*()const{return *V;}
 T* operator->(){return &*V;}
 const T* operator->()const{return &*V;}
 void Emplace(T In){V.emplace(std::move(In));}
 void Reset(){V.reset();}
};
struct FMemory {static void Memcpy(void* D,const void* S,int64 N){std::memcpy(D,S,N);}};
inline std::vector<std::string> Events;
inline void Event(std::string E){Events.push_back(std::move(E));}
using TCHAR=char;
template<class T> struct TConstArrayView64 { const T* P; int64 N; TConstArrayView64(const T* A,int64 B):P(A),N(B){} };
template<class T> auto MakeShared(T Value){return std::make_shared<T>(std::move(Value));}
enum {PF_B8G8R8A8, NAME_None, TF_Nearest, TA_Wrap};
struct FUpdateTextureRegion2D {int32 W,H;FUpdateTextureRegion2D(int,int,int,int,int32 A,int32 B):W(A),H(B){} };
"""
DYNAMIC=r"""
#pragma once
#include "CoreMinimal.h"
namespace BridgeDynamic {
struct FMesh {uint64 MaterialKey=0;TArray<uint8> Vertices;};
struct FInstance {uint32 Mesh=0,PartId=0;};
struct FBatch {uint64 Token=0;TArray<FInstance> Instances;};
struct FRigidMotion{uint64 MaterialKey=0;};
struct FSpace{
 TMap<uint32,FMesh> Meshes;
 TOptional<FBatch> Pending;
 TMap<uint64,TArray<FInstance>> Presented;
 TMap<uint32,FRigidMotion> Rigid;
 TArray<uint32> PartOrder;
 int32 ResidentVertices=0,LastInstances=0;
 uint32 MeshFrames=0,BatchFrames=0,PresentedScene=0;
};
struct FTextureUpload {uint32 Id=0;int32 Width=0,Height=0,NextRow=0;TArray<uint8> Pixels;};
}
"""
TEXTURE=r"""
#pragma once
#include "CoreMinimal.h"
class UTexture2D{
public:
 std::string Name; int32 W,H;
 bool SRGB=false,NeverStream=false; int Filter=-1,AddressX=-1,AddressY=-1;
 inline static bool FailCreate=false;
 inline static std::vector<std::unique_ptr<UTexture2D>> Created;
 inline static std::vector<std::function<void()>> Pending;
 std::vector<uint8> Bytes;
 static UTexture2D* CreateTransient(int32 W,int32 H,int,int,TConstArrayView64<uint8> Data){
   Event("create");if(FailCreate)return nullptr;
   Created.push_back(std::make_unique<UTexture2D>("texture",W,H));auto* T=Created.back().get();
   T->Bytes.assign(Data.P,Data.P+Data.N);return T;
 }
 void UpdateResource(){assert(SRGB&&NeverStream&&Filter==TF_Nearest&&AddressX==TA_Wrap&&AddressY==TA_Wrap);Event("resource");}
 template<class F>void UpdateTextureRegions(int M,int N,const FUpdateTextureRegion2D* R,int32 Pitch,int32 Bpp,uint8* Data,F Done){
   assert(M==0&&N==1&&Bpp==4&&Pitch==W*4);Event("queue");
   Pending.push_back([=]{assert(R->W==W&&R->H==H);Bytes.assign(Data,Data+W*H*4);Done(Data,R);Event("consume");});
 }
 UTexture2D(std::string N,int32 X,int32 Y):Name(N),W(X),H(Y){}
 int32 GetSizeX()const{return W;}int32 GetSizeY()const{return H;}
 void ReleaseResource(){Event(Name+":release");}
};
"""
MATERIAL=r"""
#pragma once
#include "CoreMinimal.h"
class UTexture2D;
class UMaterialInterface {public: int32 Index; explicit UMaterialInterface(int32 I):Index(I){} };
class AActor{};
class UMaterialInstanceDynamic {
public:
 std::string Name;
 int32 Base=-1;
 AActor* Outer=nullptr;
 std::map<std::string,float> Scalars;
 std::map<std::string,UTexture2D*> Textures;
 inline static std::vector<std::unique_ptr<UMaterialInstanceDynamic>> Created;
 static UMaterialInstanceDynamic* Create(UMaterialInterface* Base,AActor* Outer){
  Created.push_back(std::make_unique<UMaterialInstanceDynamic>("instance"));
  auto* M=Created.back().get();M->Base=Base->Index;M->Outer=Outer;Event("mid:create");return M;
 }
 explicit UMaterialInstanceDynamic(std::string N):Name(N){}
 void SetScalarParameterValue(const char* K,float V){Scalars[K]=V;Event(K);}
 void SetTextureParameterValue(const char* K,UTexture2D* V){Textures[K]=V;Event(K);}
 void ClearParameterValues(){Event(Name+":clear");}
};
"""
MESH=r"""
#pragma once
#include "CoreMinimal.h"
class UProceduralMeshComponent {
public:
 std::string Name;
 explicit UProceduralMeshComponent(std::string N):Name(N){}
 void SetMaterial(int32,void*){Event(Name+":unbind");}
 void DestroyComponent(){Event(Name+":destroy");}
};
"""
HARNESS=r"""
#include "BridgeDynamicAssets.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"
using namespace BridgeDynamic;
using namespace BridgeWire;

struct FBridgeDynamicAssetsTestAccess {
 static void Attach(FBridgeDynamicAssets& A,UProceduralMeshComponent& Source,UProceduralMeshComponent& Copy){
  FBridgeDynamicReflectionMesh Entry;Entry.Mesh=&Copy;A.ReflectionMeshes.Add(&Source,Entry);
 }
 static int ReflectionCount(const FBridgeDynamicAssets& A){return A.ReflectionMeshes.Num();}
 static FSpace& Space(FBridgeDynamicAssets& A,int32 I){return A.Scene.PresentSpace(I);}
 static void AddBase(FBridgeDynamicAssets& A,UMaterialInterface* M,bool Particle){(Particle?A.ParticleMaterialBases:A.DynamicMaterialBases).Add(M);}
 static UMaterialInstanceDynamic* Get(FBridgeDynamicAssets& A,AActor& Host,uint64 Key,TFunctionRef<UTexture2D*()> Atlas,TFunctionRef<float()> Clock,TFunctionRef<void(UMaterialInstanceDynamic&,bool)> Lighting){return A.GetDynamicMaterial(Host,Key,Atlas,Clock,Lighting);}
 static void AddMaterial(FBridgeDynamicAssets& A,uint64 K,UMaterialInstanceDynamic* M){A.AddMaterial(K,M);}
 static UMaterialInstanceDynamic* FindMaterial(FBridgeDynamicAssets& A,uint64 K){return A.FindMaterial(K);}
 static void AddRigid(FBridgeDynamicAssets& A,uint32 Part,UProceduralMeshComponent* C){A.AddRigid(Part,C);}
 static void AddDraw(FBridgeDynamicAssets& A,uint64 Key,UProceduralMeshComponent* C){A.AddDraw(Key,C);}
 static bool HasDraw(FBridgeDynamicAssets& A,uint64 Key){return A.HasDraw(Key);}
 static UProceduralMeshComponent* FindRigid(FBridgeDynamicAssets& A,uint32 Part){return A.FindRigid(Part);}
 static void RemoveUnreferencedRigid(FBridgeDynamicAssets& A,const TSet<uint32>& R,uint32 S){A.RemoveUnreferencedRigid(R,S);}
};

FMesh Mesh(uint64 Key,int Count){FMesh M;M.MaterialKey=Key;for(int I=0;I<Count;I++)M.Vertices.Add(1);return M;}
TSet<uint32> IDs(std::initializer_list<uint32> I){TSet<uint32> R;for(auto V:I)R.Add(V);return R;}
uint64 Key(uint32 Space,uint32 Texture,uint32 Secondary=0){return uint64(Space)<<32|uint64(Secondary)<<16|Texture;}
bool Uses(uint64 K,uint32 ID){return (K&0xffff)==ID||((K>>16)&0xffff)==ID;}
uint32 Space(uint64 K){return uint32(K>>32);}
void Expect(std::initializer_list<std::string> E){assert(Events==std::vector<std::string>(E));Events.clear();}
int main(){
 FBridgeDynamicAssets Assets;
 FSceneState S;
 using E=FSceneState::ETextureRows;
 const uint8 RowA[8]={1,2,3,4,5,6,7,8},RowB[8]={9,10,11,12,13,14,15,16};
 assert(S.AppendTextureRows(2,2,2,0,1,8,RowA,0,4)==E::Progress);
 assert(!S.AbortTexture(3));
 assert(S.AppendTextureRows(3,2,2,1,1,8,RowB,0,4)==E::Rejected);
 assert(S.AppendTextureRows(2,2,2,0,1,8,RowA,0,4)==E::Rejected);
 assert(S.AppendTextureRows(2,2,2,1,1,8,RowB,0,4)==E::Complete);
 const auto& Bytes=S.CompletedTexture().Pixels;
 assert(Bytes.Num()==16&&Bytes[0]==1&&Bytes[7]==8&&Bytes[8]==9&&Bytes[15]==16);
 auto Data=S.MoveUploadPixels();S.FinishTexture();
 assert(Data.Num()==16&&S.GetTexturePixels()==0);
 S.RecordTextureReplacement(4,0);
 assert(S.AppendTextureRows(3,2,2,0,1,8,RowA,0,4)==E::Rejected);
 assert(S.AppendTextureRows(2,2,2,0,1,8,RowA,4,4)==E::Progress);
 S.DiscardUploadIf(3);assert(!S.AbortTexture(3));
 S.DiscardUploadIf(2);assert(S.AbortTexture(3));

 // Actual owner texture transaction: incomplete, failure, explicit abort,
 // create, same-size queued update with deferred pixel borrowing, replacement.
 auto Bind=[](uint64,UMaterialInstanceDynamic*,UTexture2D*){Event("bind");};
 auto Replaced=[&]{assert(Assets.TexturePixels()>0);Event("replaced");};
 UMaterialInstanceDynamic InitialMat("initial");
 FBridgeDynamicAssetsTestAccess::AddMaterial(Assets,99,&InitialMat);
 assert(Assets.ApplyTextureRows(2,2,2,0,1,8,RowA,Bind,Replaced));Expect({});
 assert(!Assets.ApplyTextureRows(3,2,2,1,1,8,RowB,Bind,Replaced));Expect({});
 UTexture2D::FailCreate=true;
 assert(!Assets.ApplyTextureRows(2,2,2,1,1,8,RowB,Bind,Replaced));Expect({"create"});
 assert(!Assets.HasTexture(2)&&Assets.TexturePixels()==0);
 assert(Assets.AbortTexture(2));
 UTexture2D::FailCreate=false;
 assert(Assets.ApplyTextureRows(2,2,2,0,1,8,RowA,Bind,Replaced));
 assert(Assets.ApplyTextureRows(2,2,2,1,1,8,RowB,Bind,Replaced));Expect({"create","resource","bind","replaced"});
 auto* First=Assets.FindTexture(2);assert(First&&Assets.TexturePixels()==4&&First->Bytes[15]==16);
 assert(Assets.ApplyTextureRows(2,2,2,0,1,8,RowB,Bind,Replaced));
 assert(Assets.ApplyTextureRows(2,2,2,1,1,8,RowA,Bind,Replaced));Expect({"queue"});
 assert(Assets.FindTexture(2)==First&&Assets.TexturePixels()==4&&First->Bytes[0]==1);
 assert(UTexture2D::Pending.size()==1);UTexture2D::Pending[0]();UTexture2D::Pending.clear();Expect({"consume"});
 assert(First->Bytes[0]==9&&First->Bytes[15]==8);
 assert(Assets.ApplyTextureRows(2,2,1,0,1,8,RowA,Bind,Replaced));Expect({"create","resource","bind","replaced"});
 assert(Assets.FindTexture(2)!=First&&Assets.TexturePixels()==2);
 Assets.Reset();assert(Assets.TexturePixels()==0);Expect({});
 assert(Assets.ApplyTextureRows(2,2,2,0,1,8,RowA,Bind,Replaced));
 assert(Assets.ApplyTextureRows(2,2,2,1,1,8,RowB,Bind,Replaced));Expect({"create","resource","replaced"});

 // Mesh IDs can be reused in independent world/hand spaces; eviction tests
 // both spaces and both texture fields, including meshes waiting for batches.
 auto KW=Key(DynamicWorld,2),KH=Key(DynamicHand,4,2);
 assert(Assets.CanAddMesh(DynamicWorld,1,3,1,2));
 Assets.AddMesh(DynamicWorld,1,Mesh(KW,3),3);
 assert(!Assets.CanAddMesh(DynamicWorld,1,1,2,2));
 assert(!Assets.CanAddMesh(DynamicWorld,2,2,2,2));
 assert(Assets.CanAddMesh(DynamicHand,1,1,1,2));
 Assets.AddMesh(DynamicHand,1,Mesh(KH,1),1);
 assert(!Assets.EvictTexture(2,Uses,Space,[]{assert(false);}));
 assert(!Assets.EvictTexture(2,Uses,Space,[]{assert(false);}));
 Expect({});
 // Complete snapshots retire only unreferenced meshes in their own space.
 FBatch B{};B.Token=10;
 Assets.ReplaceBatch(DynamicWorld,std::move(B),IDs({}),[&](const FBatch& N,const FBatch* Prev){
  assert(N.Token==10&&!Prev&&!Assets.ReadSpace(DynamicWorld).Meshes.Contains(1));
 });
 assert(Assets.ReadSpace(DynamicHand).Meshes.Contains(1));
 assert(!Assets.EvictTexture(2,Uses,Space,[]{assert(false);}));
 FBatch B2{};B2.Token=11;
 Assets.ReplaceBatch(DynamicWorld,std::move(B2),IDs({}),[](const FBatch& N,const FBatch* P){assert(N.Token==11&&P&&P->Token==10);});
 assert(Assets.ReadSpace(DynamicWorld).BatchFrames==2);
 Assets.ReplaceBatch(DynamicHand,{},IDs({}),[](const FBatch&,const FBatch*){});


 // Stale draw, world rigid part, and material parameters clear before
 // releasing texture. Texture may be shared as a secondary material ID.
 UProceduralMeshComponent Draw("draw"),Rigid("rigid"),Reflected("reflection");
 FBridgeDynamicAssetsTestAccess::Attach(Assets,Rigid,Reflected);
 UMaterialInstanceDynamic Mat("mat");
 FBridgeDynamicAssetsTestAccess::AddDraw(Assets,KH,&Draw);FBridgeDynamicAssetsTestAccess::AddRigid(Assets,8,&Rigid);FBridgeDynamicAssetsTestAccess::AddMaterial(Assets,KH,&Mat);
 FBridgeDynamicAssetsTestAccess::Space(Assets,DynamicHand).Presented.Add(KH,{});
 {auto& W=FBridgeDynamicAssetsTestAccess::Space(Assets,DynamicWorld);W.Rigid.Add(8,{KW});W.PartOrder.Add(8);W.PresentedScene=70;}
 assert(Assets.EvictTexture(2,Uses,Space,[]{Event("evicted");}));
 Expect({"draw:unbind","draw:destroy","reflection:unbind","reflection:destroy","rigid:unbind","rigid:destroy","trace:70:8:evict","mat:clear","texture:release","evicted"});
 assert(FBridgeDynamicAssetsTestAccess::ReflectionCount(Assets)==0);
 assert(!Assets.HasTexture(2)&&!FBridgeDynamicAssetsTestAccess::HasDraw(Assets,KH)&&!FBridgeDynamicAssetsTestAccess::FindRigid(Assets,8)&&!FBridgeDynamicAssetsTestAccess::FindMaterial(Assets,KH));
 assert(!Assets.ReadSpace(DynamicHand).Presented.Contains(KH)&&Assets.ReadSpace(DynamicWorld).PartOrder.IsEmpty()&&Assets.TexturePixels()==0);

 UProceduralMeshComponent R2("r2"),R3("r3"),D2("d2");
 FBridgeDynamicAssetsTestAccess::AddRigid(Assets,9,&R2);FBridgeDynamicAssetsTestAccess::AddRigid(Assets,10,&R3);
 {auto& W=FBridgeDynamicAssetsTestAccess::Space(Assets,DynamicWorld);W.Rigid.Add(9,{KW});W.Rigid.Add(10,{KW});}
 UProceduralMeshComponent R3Copy("r3copy"),D2Copy("d2copy");
 FBridgeDynamicAssetsTestAccess::Attach(Assets,R3,R3Copy);
 FBridgeDynamicAssetsTestAccess::RemoveUnreferencedRigid(Assets,IDs({9}),71);
 Expect({"r3copy:unbind","r3copy:destroy","r3:destroy","trace:71:10:remove"});
 assert(FBridgeDynamicAssetsTestAccess::ReflectionCount(Assets)==0);
 FBridgeDynamicAssetsTestAccess::AddDraw(Assets,KH,&D2);
 FBridgeDynamicAssetsTestAccess::Attach(Assets,D2,D2Copy);
 assert(Assets.ApplyTextureRows(2,2,2,0,1,8,RowA,Bind,Replaced));
 assert(Assets.ApplyTextureRows(2,2,2,1,1,8,RowB,Bind,Replaced));Expect({"create","resource","replaced"});
 Assets.Reset();
 // Reset follows original component teardown, drops reflected references
 // rather than asserting explicit texture ReleaseResource has occurred.
 Expect({"d2copy:destroy","r2:destroy","trace:70:9:reset","d2:destroy"});
 assert(FBridgeDynamicAssetsTestAccess::ReflectionCount(Assets)==0&&!Assets.HasReflectedEmitters());
 assert(!FBridgeDynamicAssetsTestAccess::FindRigid(Assets,9)&&Assets.TextureCount()==0&&Assets.DrawCount()==0&&Assets.TexturePixels()==0);
 assert(!Assets.ReadSpace(DynamicWorld).Pending&&!Assets.ReadSpace(DynamicHand).Pending);
 // Actual material creation fragment: actor lifetime base references survive reset,
 // whereas material instance cache does not. Lazy atlas/clock/light calls and
 // parameter sequence are observed, including fallback and special portal paths.
 FBridgeDynamicAssets MaterialAssets;AActor Host;
 std::vector<std::unique_ptr<UMaterialInterface>> Bases;
 for(int I=0;I<11;I++){Bases.push_back(std::make_unique<UMaterialInterface>(I));
  FBridgeDynamicAssetsTestAccess::AddBase(MaterialAssets,I==9?nullptr:Bases.back().get(),false);}
 for(int I=0;I<8;I++){Bases.push_back(std::make_unique<UMaterialInterface>(20+I));FBridgeDynamicAssetsTestAccess::AddBase(MaterialAssets,Bases.back().get(),true);}
 UTexture2D AtlasTexture("atlas",1,1);int ClockCalls=0,AtlasCalls=0,LightCalls=0;
 auto Atlas=[&](){++AtlasCalls;return &AtlasTexture;};
 auto Clock=[&](){++ClockCalls;return 23.5f;};
 auto Light=[&](UMaterialInstanceDynamic&,bool Packed){++LightCalls;Event(Packed?"packed":"light");};
 auto MK=[](int Space,int Shader,int Blend,int Tex=1,int Secondary=0){return uint64(Shader)<<36|uint64(Secondary)<<24|uint64(Space)<<20|uint64(Tex)<<8|Blend;};
 auto G=[&](uint64 K){return FBridgeDynamicAssetsTestAccess::Get(MaterialAssets,Host,K,Atlas,Clock,Light);};
 const auto Standard=MK(DynamicHand,DynamicShaderStandard,BlendAlpha);
 auto* Hand=G(Standard);assert(Hand->Base==1&&Hand->Outer==&Host&&AtlasCalls==1&&LightCalls==1&&ClockCalls==0);
 Expect({"mid:create","light","BlockEmissionMode","DynamicTexture","PointSampleBlockAtlas"});
 assert(G(Standard)==Hand&&AtlasCalls==1&&LightCalls==1);Expect({});
 auto* End=G(MK(DynamicWorld,DynamicShaderEndGateway,BlendMasked,1,1));
 assert(End->Base==5&&End->Scalars["PortalLayers"]==16&&End->Scalars["PortalTime"]==23.5f&&AtlasCalls==3&&ClockCalls==1);
 Expect({"mid:create","EndSkyTexture","EndPortalTexture","PortalLayers","PortalTime"});
 auto* Particle=G(MK(DynamicParticles,DynamicShaderStandard,BlendAdd|ParticleNoDepthTest,0));
 assert(Particle->Base==26&&Particle->Scalars["AdditiveUsesAlpha"]==0);
 Expect({"mid:create","packed","AdditiveUsesAlpha"});
 MaterialAssets.UpdatePortalTime(Clock);Expect({"PortalTime"});assert(ClockCalls==2);
 MaterialAssets.UpdateLighting(Light);Expect({"light","packed"});
 MaterialAssets.Reset();auto* Again=G(Standard);assert(Again!=Hand&&Again->Base==1);Expect({"mid:create","light","BlockEmissionMode","DynamicTexture","PointSampleBlockAtlas"});

}
"""

class DynamicSceneTests(unittest.TestCase):
    def test_actual_owner_compiled_with_resource_recording_stubs(self):
        compiler=os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++") or shutil.which("cl.exe")
        if not compiler:self.skipTest("No portable C++ compiler")
        with tempfile.TemporaryDirectory(prefix="vox-dynamic") as t:
            d=Path(t)
            for n in ("BridgeDynamicAssets.h","BridgeDynamicAssets.cpp","BridgeDynamicSceneState.h","BridgeDynamicSceneState.cpp"):
                shutil.copyfile(SOURCE/n,d/n)
            for n in ("Templates","Engine","Materials"):(d/n).mkdir()
            files={"CoreMinimal.h":CORE,"BridgeDynamic.h":DYNAMIC,
                   "BridgeWire.h":'#pragma once\nclass AActor; class ACameraActor; class USceneComponent; namespace BridgeWire{enum class ELocalPlayerView : uint8{None,FirstPerson}; constexpr int DynamicWorld=0,DynamicHand=1,DynamicSpaceCount=4,MaxDynamicScenePixels=1024,DynamicParticles=3; constexpr uint8 DynamicTextSurface=32,DynamicShaderStandard=0,DynamicShaderEndPortal=1,DynamicShaderEndGateway=2,DynamicShaderAdditive=3,DynamicShaderUnlit=4,DynamicShaderSubmergedItem=5,BlendMasked=0,BlendAlpha=1,BlendAddAlpha=2,BlendAdd=4,ParticleBlendMask=7,ParticleNoDepthTest=8; constexpr uint32 DynamicWhite=0,DynamicBlockAtlas=1;}\n',
                   "Templates/Function.h":'#pragma once\n#include "CoreMinimal.h"\n',
                   "BridgeDynamicAssets.generated.h":"",
                   "Engine/Texture2D.h":TEXTURE,"Materials/MaterialInstanceDynamic.h":MATERIAL,"ProceduralMeshComponent.h":MESH,
                   "BridgeAdoptionTrace.h":'#pragma once\n#include "CoreMinimal.h"\nnamespace BridgeAdoptionTrace{inline void Record(uint32 S,const char*,uint32 I,const char* R){Event("trace:"+std::to_string(S)+":"+std::to_string(I)+":"+R);}}\n',
                   "harness.cpp":HARNESS}
            for n,v in files.items():(d/n).write_text(v)
            source=(SOURCE/"BridgeDynamic.cpp").read_text()
            helpers=source[source.index("    enum EDynamicBaseMaterial"):source.index("    static_assert(BridgeWire::MaxDynamicTextures")]
            for fn in ("SpaceId","TextureId","SecondaryTextureId","ShaderKindId","BlendFlags","IsEndPortalShader"):
                import re
                m=re.search(r"    (?:uint32|uint8|bool) "+fn+r"\([^\n]+\n    \{.*?\n    \}", source, re.S)
                self.assertIsNotNone(m,fn)
                helpers+=m.group(0)+"\n"
            get=source[source.index("UMaterialInstanceDynamic* FBridgeDynamicAssets::GetDynamicMaterial"):source.index("void ABridgeViewer::UpdateDynamicLighting")]
            lighting=source[source.index("void FBridgeDynamicAssets::UpdateLighting"):source.index("void ABridgeViewer::PresentDynamicMeshes")]
            portal=source[source.index("void FBridgeDynamicAssets::UpdatePortalTime"):source.index('#include "BridgeParticleReflections.inl"')]
            (d/"material.cpp").write_text('#include "BridgeDynamicAssets.h"\n#include "Engine/Texture2D.h"\n#include "Materials/MaterialInstanceDynamic.h"\nnamespace {using namespace BridgeWire;\n'+helpers+'}\n'+get+lighting+portal)
            units=["BridgeDynamicAssets.cpp","BridgeDynamicSceneState.cpp","material.cpp","harness.cpp"]
            binary=d/("h.exe" if os.name=="nt" else "h")
            if Path(compiler).stem.lower()=="cl":
                cmd=[compiler,"/nologo","/std:c++17","/EHsc","/utf-8","/I.",*units,"/Fe:"+str(binary)]
            else:
                cmd=[compiler,"-std=c++17","-Wall","-Wextra","-Werror","-I.",*units,"-o",str(binary)]
            r=subprocess.run(cmd,cwd=d,capture_output=True,text=True,timeout=90)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
            r=subprocess.run([str(binary)],cwd=d,capture_output=True,text=True,timeout=10)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)

    def test_reflected_ownership_and_original_texture_wire_path(self):
        header=(SOURCE/"BridgeViewer.h").read_text()
        owner=(SOURCE/"BridgeDynamicAssets.h").read_text()
        dynamic=(SOURCE/"BridgeDynamic.cpp").read_text()
        self.assertIn("UPROPERTY()\n    FBridgeDynamicAssets DynamicAssets;",header)
        self.assertIn("USTRUCT()\nstruct FBridgeDynamicAssets",owner)
        self.assertEqual(owner.count("UPROPERTY()"),8)
        self.assertIn("USTRUCT()\nstruct FBridgeDynamicReflectionMesh",owner)
        self.assertRegex(owner,r"UPROPERTY\(\)\s*TObjectPtr<UProceduralMeshComponent> Mesh = nullptr;")
        for n in ("Textures","Rigid","Materials","Components","ReflectionMeshes"):
            self.assertRegex(owner,r"UPROPERTY\(\)\s*TMap<[^\n]+> "+n+r";")
        self.assertNotRegex(header,r"\b(DynamicSpaces|DynamicTextureUpload|DynamicTexturePixels|DynamicTextures|RigidDynamicComponents|DynamicMaterials|DynamicComponents)\b")
        path=dynamic[dynamic.index("bool ABridgeViewer::ApplyDynamicTextureRows"):]
        anchors=["Reader.U32() != SceneState.Serial()","DynamicTextureHeaderBytes + RowBytes","DynamicAssets.ApplyTextureRows"]
        pos=0
        for a in anchors:pos=path.index(a,pos)+len(a)
        path=(SOURCE/"BridgeDynamicAssets.cpp").read_text()
        anchors=["AppendTextureRows","ETextureRows::Complete","Scene.MoveUploadPixels()","Existing->UpdateTextureRegions","Scene.FinishTexture()","UTexture2D::CreateTransient",
                 "Texture->UpdateResource()","Textures.Add","Scene.RecordTextureReplacement","VisitMaterials","Scene.FinishTexture()","OnReplacement()"]
        pos=path.index("bool FBridgeDynamicAssets::ApplyTextureRows")
        for a in anchors:pos=path.index(a,pos)+len(a)
        self.assertNotIn("SceneState()",owner)
        self.assertNotIn("DynamicAssets.SceneState()",dynamic)
        self.assertNotIn("DynamicAssets.PresentSpace(",dynamic)
        self.assertNotIn("void PresentSpace(",owner)
        owner_path=dynamic[dynamic.index("void FBridgeDynamicAssets::PresentMeshes"):]
        anchors=["FPlatformTime::Seconds()","BridgeQuality::HardwareLighting()","Scene.PresentSpace(Space)",
                 "PerfCapture.PresentWorld","State.PartOrder.Reset()","State.Playback.Advance(","State.Pending->Instances",
                 "FindRigid(Part)","NewObject<UProceduralMeshComponent>(&Host)","AddRigid(Part, Component)",
                 "UpdateComponent(*Component, State, {Local}","Motion.Push(","Component->RegisterComponent()",
                 "RemoveUnreferencedRigid","State.Presented","RemoveDraw(","Draws)","NewObject<UProceduralMeshComponent>(&Host)",
                 "GetHandParent()","SetupAttachment(","Component->RegisterComponent()","AddDraw(","UpdateComponent(*Component, State, Draw.Value",
                 "PerfCapture.Mark(FBridgePerfCommand::EStage::WorldApplied","State.Pending.Reset()","State.Presented = MoveTemp(Draws)",
                 "Scene.PresentSpace(DynamicWorld)","BridgeQuality::DynamicRayRange()","ReadSpace(DynamicLocalPlayer)",
                 "ReadSpace(DynamicHand)","Motion.Sample(Now)","World.Playback.LastPresentedAt",
                 "SetFirstPersonFieldOfView"]
        pos=0
        for a in anchors:pos=owner_path.index(a,pos)+len(a)
        self.assertIn("DynamicAssets.PresentMeshes(*this, *Camera", dynamic)
        self.assertNotIn("DynamicMaterialBases",header)
        self.assertNotIn("ParticleMaterialBases",header)
        for n in ("DynamicMaterialBases","ParticleMaterialBases"):
            self.assertRegex(owner,r"UPROPERTY\(\)\s*TArray<TObjectPtr<UMaterialInterface>> "+n+r";")
        material=dynamic[dynamic.index("UMaterialInstanceDynamic* FBridgeDynamicAssets::GetDynamicMaterial"):]
        anchors=["FindMaterial(Key)","DynamicMaterialBases.IsValidIndex","ParticleMaterialBases[","if (!MaterialBase)",
                 "UMaterialInstanceDynamic::Create(MaterialBase, &Host)","auto ResolveTexture","BlockAtlas()","FindTexture(Id)",
                 "SetTextureParameterValue(TEXT(\"EndSkyTexture\")","SetTextureParameterValue(TEXT(\"EndPortalTexture\")",
                 "PortalLayers","PortalTime","AddMaterial(Key, Material)","ApplyLightFallback","BlockEmissionMode",
                 "AdditiveUsesAlpha","DynamicTexture","PointSampleBlockAtlas","AddMaterial(Key, Material)"]
        pos=0
        for a in anchors:pos=material.index(a,pos)+len(a)
        load=dynamic[dynamic.index("void FBridgeDynamicAssets::LoadMaterials"):]
        anchors=["M_McDynamicMasked","DynamicMaterialBases.Add(Material)","Material->EnsureIsComplete()",
                 "M_McDynamicHandTranslucent","HandTranslucent->EnsureIsComplete()","DynamicMaterialBases.Add(HandTranslucent)",
                 "M_McDynamicSubmergedItem","DynamicMaterialBases.Add(SubmergedItem)","SubmergedItem->EnsureIsComplete()",
                 "ParticleModes[]","ParticleMaterialBases.Add(Material)","Material->EnsureIsComplete()"]
        pos=0
        for a in anchors:pos=load.index(a,pos)+len(a)
        self.assertIn("DynamicAssets.UpdatePortalTime",dynamic)
        self.assertNotIn("ABridgeViewer::GetDynamicMaterial",dynamic)
        self.assertNotIn("DynamicAssets.VisitMaterials",dynamic)


        self.assertIn("return DynamicAssets.EvictTexture(Id, UsesTexture, SpaceId",dynamic)

if __name__=="__main__":unittest.main()
