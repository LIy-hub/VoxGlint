"""Exercise actual bridge-side offline terrain ownership against portable adapters."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from architecture.portable_cpp import compile_contract
from test_arch_near_terrain_queue import CORE

ROOT=Path(__file__).resolve().parents[1]
P=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
STUB=CORE.replace(" V* Find(const K& Key){", " V FindRef(const K& Key)const{auto* P=Find(Key);return P?*P:V{};}\n V* Find(const K& Key){").replace(
    "class TSet {", "class TSet {").replace(
    " class Iterator{\n  TSet&", " TArray<K> Array() const{TArray<K> A;for(auto& K0:Items)A.Add(K0);return A;}\n class Iterator{\n  TSet&"
)+r'''
#define TEXT(X) X
#define UE_LOG(...) do{}while(0)
struct FString:std::string {using std::string::string; void Reset(){clear();}};
struct FIntPoint{int32 X=0,Y=0; FIntPoint()=default; FIntPoint(int32 A,int32 B):X(A),Y(B){} bool operator==(const FIntPoint& B)const{return X==B.X&&Y==B.Y;} FIntPoint operator*(int32 S)const{return {X*S,Y*S};} FIntPoint operator+(FIntPoint B)const{return {X+B.X,Y+B.Y};}};
template<class T> struct TWeakObjectPtr{T* P=nullptr;T* Get()const{return P;}bool IsValid()const{return P!=nullptr;}void Reset(){P=nullptr;}void operator=(T* V){P=V;}};
'''
ACTOR=r'''
#pragma once
#include "CoreMinimal.h"
class AVoxelClipmapActor{
public:
 std::vector<int> Calls;
 void SetVoxelSource(void* P){assert(P==nullptr); Calls.push_back(1);}
 void Destroy(){Calls.push_back(2);}
};
'''
TEST=r'''
#include "BridgeOfflineTerrainState.h"
#if PLATFORM_WINDOWS
#include "VoxelClipmapActor.h"
#endif
int main(){
 FBridgeOfflineTerrainState S;
 assert(S.Epoch()==0&&!S.IsTracking()&&!S.IsMaskDirty()&&S.Revision()==0);
 S.SetIdentity(FString("save"),FString("dimension"));S.SetTracking(4,true);
 assert(S.SaveDirectory()=="save"&&S.DimensionId()=="dimension"&&S.Epoch()==4&&S.IsTracking());
 assert(S.TrySaveProbe(10)&&!S.TrySaveProbe(10.999)&&S.TrySaveProbe(11));
 const FIntPoint A(2,3), B(6,7);int First=0;
 auto Audit=[&]{++First;assert(S.HasDrawnColumn(A));assert(!S.HasMaskDelta(A));};
 S.SetSectionMask(A,0,Audit); assert(First==0&&!S.IsMaskDirty()&&S.Revision()==0);
 S.SetSectionMask(A,1,Audit);assert(First==1&&S.Revision()==1&&S.SectionDelta().FindRef(A)==1&&S.IsMaskDirty());
 S.SetSectionMask(A,1,Audit);assert(First==1&&S.Revision()==1);
 S.SetSectionMask(A,3,Audit);assert(First==1&&S.Revision()==2&&S.SectionDelta().FindRef(A)==3);
 S.ClearMaskDelta();assert(!S.IsMaskDirty()&&!S.HasMaskDelta(A)&&S.HasDrawnColumn(A)&&S.SectionMasks().FindRef(A)==3);
 S.SetSectionMask(A,0,Audit);assert(!S.HasDrawnColumn(A)&&S.HasMaskDelta(A)&&S.SectionDelta().Contains(A)&&S.SectionDelta().FindRef(A)==0&&S.Revision()==3);
 S.ClearMaskDelta();S.SetSectionMask(A,0xFFFFFFFFu,Audit);assert(First==2&&S.Revision()==4);
 S.RecordSaved(A);S.RecordSaved(A);S.RecordMaterialRegion({0,0});S.RecordMaterialRegion({1,0});
 int Count=0;
 S.FlushSavedColumns([&](const TArray<FIntPoint>& C){assert(C.Num()==1024); ++Count;});
 S.FlushSavedColumns([&](const TArray<FIntPoint>& C){assert(C.Num()==1024); ++Count;});
 S.FlushSavedColumns([&](const TArray<FIntPoint>&){assert(false);});
 assert(Count==2);
 S.RecordSaved(B);S.RecordMaterialRegion({2,0});
#if PLATFORM_WINDOWS
 AVoxelClipmapActor Actor;
 S.SetActor(&Actor);assert(S.HasActor()&&S.Actor()==&Actor);S.Unload();
 assert(!S.HasActor()&&S.Actor()==nullptr&&Actor.Calls==std::vector<int>({1,2}));
 S.Unload();assert(Actor.Calls.size()==2);
#endif
 assert(S.IsTracking()&&S.Epoch()==4);S.ClearWorldData();
 assert(S.Epoch()==0&&S.SaveDirectory().empty()&&S.DimensionId().empty()&&S.SectionMasks().IsEmpty()&&S.SectionDelta().IsEmpty());
 assert(S.Revision()==4&&S.IsMaskDirty()&&S.IsTracking()); // old reset split around host ring atlas flag
 S.FinishWorldReset();assert(S.Revision()==5&&!S.IsTracking()&&!S.IsMaskDirty());assert(S.TrySaveProbe(0));
 S.FlushSavedColumns([&](const TArray<FIntPoint>&){assert(false);});
 S.SetTracking(99,false);assert(S.Epoch()==0&&!S.IsTracking());
}
'''
class OfflineTerrainTest(unittest.TestCase):
    def test_actual_state(self):
        with tempfile.TemporaryDirectory() as td:
            q=Path(td)
            (q/"CoreMinimal.h").write_text(STUB)
            (q/"VoxelClipmapActor.h").write_text(ACTOR)
            (q/"test.cpp").write_text(TEST)
            for win in (0,1):
                exe=compile_contract(q/"test.cpp", P, definitions=(f"PLATFORM_WINDOWS={win}",),
                                     extra=(P/"BridgeOfflineTerrainState.cpp",))
                subprocess.run([str(exe)],check=True)
    def test_production_order(self):
        s=(P/"BridgeOfflineClipmap.cpp").read_text()
        def ordered(*anchors):
            prev=0
            for a in anchors:
                prev=s.index(a,prev)+len(a)
        ordered("OfflineTerrain.SetActor(Actor)","Actor->EnableLoadedChunkMask()","Actor->SetVoxelSource(","OfflineTerrain.MarkMaskDirty()")
        ordered("OfflineTerrain.FlushSavedColumns(", "Actor->QueueSavedColumns(Columns)", "if (OfflineTerrain.IsMaskDirty())", "Actor->SetLoadedChunkSections(OfflineTerrain.SectionMasks())", "Actor->ApplyLoadedChunkSectionChanges(OfflineTerrain.SectionDelta())","OfflineTerrain.ClearMaskDelta()")
        ordered("void ABridgeViewer::ResetOfflineClipmap()", "ResetExternalClipmap()", "UnloadOfflineClipmap()", "DynamicClipmapMaterials->FlushPersistence()", "OfflineTerrain.ClearWorldData()", "bClipmapRing0Pushed = false", "OfflineTerrain.FinishWorldReset()")
        ordered("void ABridgeViewer::RefreshOfflineClipmapColumn(", "Region->GetSceneProxy()", "OfflineTerrain.SetSectionMask(", "Region->QueueClipmapMaskReadinessAudit")
        self.assertIn("FBridgeOfflineTerrainState OfflineTerrain;",(P/"BridgeViewer.h").read_text())
if __name__=="__main__": unittest.main()
