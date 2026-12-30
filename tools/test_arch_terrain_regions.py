"""Actual reflected terrain owner compiled with recording UE component/RT stubs."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
from test_arch_near_terrain_queue import CORE as NEAR_CORE

ROOT=Path(__file__).resolve().parents[1]
SOURCE=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
CORE=NEAR_CORE.replace("#include <cassert>","#include <cassert>\n#include <string>")
CORE=CORE.replace("using uint8=uint8_t;", "#define USTRUCT(...)\n#define UPROPERTY(...)\n#define GENERATED_BODY()\n#define TEXT(X) X\n#define UE_CLOG(...) ((void)0)\nusing uint8=uint8_t;")
CORE=CORE.replace("struct FIntVector", "struct FIntPoint{int X=0,Y=0;bool operator==(const FIntPoint& V)const{return X==V.X&&Y==V.Y;}};\nstruct FIntVector")
CORE=CORE.replace(" void Reset(){V.clear();}"," void Reset(){V.clear();}\n void Reserve(int32 N){V.reserve(N);}\n template<class F> bool ContainsByPredicate(F Predicate)const{for(const auto& X:V)if(Predicate(X))return true;return false;}")
CORE=CORE.replace(" bool Contains(const K& Key)const{return Find(Key)!=nullptr;}", " bool Contains(const K& Key)const{return Find(Key)!=nullptr;}\n V FindRef(const K& Key)const{auto P=Find(Key);return P?*P:V{};}")
CORE+=r"""
template<class T> struct TObjectPtr {
 T* P=nullptr;
 TObjectPtr()=default;
 TObjectPtr(T* In):P(In){}
 T* Get()const{return P;} T* operator->()const{return P;}
 operator T*()const{return P;}
};
inline std::vector<std::string> Events;
inline void Event(std::string E){Events.push_back(std::move(E));}
struct FVector {double X,Y,Z;FVector operator*(double S)const{return {X*S,Y*S,Z*S};}};
class USceneComponent {};
class AActor {};
class UMaterialInstanceDynamic {};
template<class T> T* NewObject(AActor*) {return new T();}
"""
COMPONENT=r"""
#pragma once
#include "CoreMinimal.h"
class FRHICommandListImmediate{};
namespace McTerrain {
constexpr int LayerCount=2;
struct FShadowAtlasCoverage {};
struct FSectionUpdate {int Slot; struct {struct {bool IsValid;} Bounds;} Data;};
using FRegionRenderUpload=std::function<void(FRHICommandListImmediate&)>;
inline FIntPoint RegionOf(FIntVector S,int W){return { S.X/W,S.Z/W };}
inline int SlotOf(FIntVector S,int Min,int W){return (S.Y-Min)*W*W+(S.Z%W)*W+S.X%W;}
}
class UMcTerrainRegionComponent {
 static int Next;
 std::string Name;
 TSet<int> Slots;
 bool Registered=false;
public:
 UMcTerrainRegionComponent():Name("region"+std::to_string(++Next)){Event(Name+":new");}
 struct FCaveGlowSnapshot {std::string Name;};
 bool ReadCaveGlowSnapshot(FCaveGlowSnapshot& Snapshot)const{
  Event(Name+":snapshot");if(!Registered||Slots.Num()==0)return false;
  Snapshot.Name=Name;return true;
 }
 void EnableOptimizedPipeline(){Event(Name+":optimized");}
 void SetupAttachment(USceneComponent* Root){assert(Root);Event(Name+":attach");}
 void SetVisibility(bool Visible){Event(Name+(Visible?":show":":hide"));}
 void SetRelativeLocation(FVector L){Event(Name+":location:"+std::to_string(int(L.X))+":"+std::to_string(int(L.Y))+":"+std::to_string(int(L.Z)));}
 void SetMaterial(int32 Layer,UMaterialInstanceDynamic*){Event(Name+":mat"+std::to_string(Layer));}
 void ApplyQualitySettings(bool A,bool B,bool C){Event(Name+":quality:"+std::to_string(A)+std::to_string(B)+std::to_string(C));}
 int32 GetSectionCount()const{return Slots.Num();}
 bool HasSection(int Slot)const{return Slots.Contains(Slot);}
 bool IsRegistered()const{return Registered;}
 void RegisterComponent(){Registered=true;Event(Name+":register");}
 void DestroyComponent(){Event(Name+":destroy");delete this;}
 void MarkRenderTransformDirty(){Event(Name+":dirty");}
 void InvalidateMaskedShadows(const McTerrain::FShadowAtlasCoverage* Changed){Event(Name+(Changed?":alpha":":allshadow"));}
 bool UpdateSections(TArray<McTerrain::FSectionUpdate>&& Updates,TArray<McTerrain::FRegionRenderUpload>& Work){
  Event(Name+":update");for(auto& U:Updates){if(U.Data.Bounds.IsValid)Slots.Add(U.Slot);else Slots.Remove(U.Slot);}
  // Work deliberately self-owned and runnable after component destruction.
  std::string Captured=Name;
  Work.Add([Captured](FRHICommandListImmediate&){Event(Captured+":rt");});
  return true;
 }
};
inline int UMcTerrainRegionComponent::Next=0;
"""
RENDER=r"""
#pragma once
#include "McTerrainRegionComponent.h"
inline std::vector<std::function<void(FRHICommandListImmediate&)>> RT;
struct Enqueue {
 template<class F>void operator()(F Job){Event("enqueue");RT.emplace_back(std::move(Job));}
};
#define ENQUEUE_RENDER_COMMAND(X) Enqueue{}
inline void DrainRT(){FRHICommandListImmediate R;for(auto& Job:RT)Job(R);RT.clear();}
"""
HARNESS=r"""
#include "BridgeTerrainRegions.h"
#include "RenderingThread.h"
void Expect(std::initializer_list<std::string> E){assert(Events==std::vector<std::string>(E));Events.clear();}
int main(){
 AActor Actor;USceneComponent Root;UMaterialInstanceDynamic Mat;
 TArray<TObjectPtr<UMaterialInstanceDynamic>> Mats;Mats.Add(&Mat);Mats.Add(&Mat);
 FBridgeTerrainRegions Owner;
 auto Publish=[&](FBridgeTerrainRegions::FUpdates& U){
   Owner.Publish(U,{Actor,&Root,Mats,2,-64,true,[](UMcTerrainRegionComponent& S){S.ApplyQualitySettings(true,false,true);}},false,1);
 };
 // Removal-only work on nonexistent region must not allocate a component.
 FBridgeTerrainRegions::FUpdates U;
 TArray<McTerrain::FSectionUpdate> A;A.Add({1,{{false}}});
 U.Add({0,0},std::move(A));Publish(U);Expect({});
 assert(Owner.RegionCount()==0&&Owner.SectionCount()==0);
 Owner.SetHiddenForSpace(true);Expect({});
 U.Reset();A.Reset();A.Add({0,{{true}}});A.Add({1,{{true}}});
 U.Add({1,2},std::move(A));Publish(U);
 // exact GT phase order including actor registration AFTER RT enqueue.
 Expect({"region1:new","region1:optimized","region1:attach","region1:hide","region1:location:32:-64:64",
         "region1:mat0","region1:mat1","region1:quality:101","region1:update","enqueue","region1:register"});
 assert(Owner.RegionCount()==1&&Owner.SectionCount()==2&&Owner.IsHiddenForSpace());
 Owner.VisitCaveGlowSnapshots([](UMcTerrainRegionComponent::FCaveGlowSnapshot&& Snapshot){Event(Snapshot.Name+":visit");});
 Expect({"region1:snapshot","region1:visit"});
 assert(Owner.HasSection({2,-4,4},-64,2));
 assert(RT.size()==1);
 DrainRT();Expect({"region1:rt"});
 Owner.SetHiddenForSpace(false);Owner.SetHiddenForSpace(false);Expect({"region1:show"});
 McTerrain::FShadowAtlasCoverage Alpha;
 Owner.InvalidateMaskedShadows(&Alpha);Owner.InvalidateMaskedShadows();Owner.ApplyQuality(false,true,false);
 Expect({"region1:alpha","region1:allshadow","region1:quality:010"});
 U.Reset();A.Reset();A.Add({1,{{false}}});U.Add({1,2},std::move(A));Publish(U);
 Expect({"region1:update","enqueue","region1:dirty"});
 assert(Owner.SectionCount()==1);
 DrainRT();Expect({"region1:rt"});
 // Empty registered region queues its update, then destroys the GT component;
 // late render work owns only its payload, not the removed component.
 U.Reset();A.Reset();A.Add({0,{{false}}});U.Add({1,2},std::move(A));Publish(U);
 Expect({"region1:update","enqueue","region1:destroy"});
 assert(Owner.SectionCount()==0&&Owner.RegionCount()==0&&!Owner.FindRegion({1,2}));
 Owner.VisitCaveGlowSnapshots([](UMcTerrainRegionComponent::FCaveGlowSnapshot&&){assert(false);});Expect({});
 DrainRT();Expect({"region1:rt"});
 U.Reset();A.Reset();A.Add({0,{{true}}});U.Add({0,0},std::move(A));Publish(U);
 Expect({"region2:new","region2:optimized","region2:attach","region2:location:0:-64:0","region2:mat0",
         "region2:mat1","region2:quality:101","region2:update","enqueue","region2:register"});
 Owner.SetHiddenForSpace(true);Owner.Reset();Owner.Reset();
 Expect({"region2:hide","region2:destroy"});
 assert(!Owner.IsHiddenForSpace()&&Owner.SectionCount()==0&&Owner.RegionCount()==0);
 DrainRT();Expect({"region2:rt"});
}
"""


class TerrainRegionsTests(unittest.TestCase):
    def test_actual_owner_publish_and_late_render_record(self):
        compiler=os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++")
        if not compiler:self.skipTest("No portable C++ compiler")
        with tempfile.TemporaryDirectory(prefix="vox-regions-") as tmp:
            d=Path(tmp)
            for n in ("BridgeTerrainRegions.h","BridgeTerrainRegions.cpp"):shutil.copyfile(SOURCE/n,d/n)
            for folder in ("Templates","GameFramework","Materials","ProfilingDebugging"):(d/folder).mkdir()
            files={"CoreMinimal.h":CORE,"McTerrainRegionComponent.h":COMPONENT,"BridgeTerrainRegions.generated.h":"",
                   "BridgeWire.h":'#pragma once\n#include "CoreMinimal.h"\nnamespace BridgeWire {constexpr double BlockSize=1;inline FVector ToUnreal(double X,double Y,double Z){return {X,Y,Z};}}\n',
                   "Templates/Function.h":'#pragma once\n#include "CoreMinimal.h"\n',
                   "GameFramework/Actor.h":'#pragma once\n#include "CoreMinimal.h"\n',
                   "Materials/MaterialInstanceDynamic.h":'#pragma once\n#include "CoreMinimal.h"\n',
                   "ProfilingDebugging/CpuProfilerTrace.h":'#pragma once\n#define TRACE_CPUPROFILER_EVENT_SCOPE(X) ((void)0)\n',
                   "ProfilingDebugging/CsvProfiler.h":'#pragma once\n#define CSV_DECLARE_CATEGORY_EXTERN(X)\n#define CSV_CUSTOM_STAT(...) ((void)0)\n',
                   "RenderingThread.h":RENDER,"RHICommandList.h":'#pragma once\n#include "McTerrainRegionComponent.h"\n',
                   "harness.cpp":HARNESS}
            # Production log macro consumes all arguments in UE. Capture the
            # format/args in this adapter so -Werror does not flag them unused.
            files["CoreMinimal.h"]=CORE.replace("#define UE_CLOG(...) ((void)0)","#define UE_CLOG(Cond, Cat, Level, Format, ...) do{(void)(Cond);(void)(Format);UseArgs(__VA_ARGS__);}while(false)")+r"""
template<class... T>void UseArgs(T&&... A){((void)A,...);}
"""
            for n,v in files.items():(d/n).write_text(v)
            r=subprocess.run([compiler,"-std=c++17","-Wall","-Wextra","-Werror","-I",str(d),
                              str(d/"BridgeTerrainRegions.cpp"),str(d/"harness.cpp"),"-o",str(d/"h")],
                             capture_output=True,text=True,timeout=30)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
            r=subprocess.run([str(d/"h")],capture_output=True,text=True,timeout=15)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)

    def test_reflected_owner_and_production_order(self):
        h=(SOURCE/"BridgeViewer.h").read_text()
        oh=(SOURCE/"BridgeTerrainRegions.h").read_text()
        cpp=(SOURCE/"BridgeTerrainRegions.cpp").read_text()
        mesh=(SOURCE/"BridgeMesher.cpp").read_text()
        self.assertIn("UPROPERTY()\n    FBridgeTerrainRegions RegionOwner;",h)
        self.assertIn("UPROPERTY()\n    TMap<FIntPoint, TObjectPtr<UMcTerrainRegionComponent>> Regions;",oh)
        self.assertNotIn("ABridgeViewer",oh)
        self.assertNotIn("ABridgeViewer",cpp)
        def ordered(text,items):
            pos=0
            for item in items:pos=text.index(item,pos)+len(item)
        ordered(cpp[cpp.index("void FBridgeTerrainRegions::Publish"):],[
            "ContainsByPredicate","NewObject","SetupAttachment","SetRelativeLocation","SetMaterial",
            "ApplyCreationQuality","Regions.Add","LoadedSections -=","UpdateSections","LoadedSections +=",
            "ENQUEUE_RENDER_COMMAND(UploadMinecraftTerrainFrame)","Uploads = MoveTemp(RenderUploads)",
            "Upload(RHICmdList)","DestroyComponent()","Regions.Remove","RegisterComponent()","MarkRenderTransformDirty()"])
        self.assertNotIn("this",cpp[cpp.index("ENQUEUE_RENDER_COMMAND(UploadMinecraftTerrainFrame)"):cpp.index("int32 MarkedTerrainTransforms")])
        ordered(mesh,["RegionOwner.Publish(Commits","// The render pipe sees UploadMinecraftTerrainFrame","LightCommits"])
        self.assertIn("RegionOwner.InvalidateMaskedShadows(bWideFilter ? nullptr : &ChangedAlpha);",(SOURCE/"BridgeAtlasPatch.cpp").read_text())

if __name__=="__main__":unittest.main()
