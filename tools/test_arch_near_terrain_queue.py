"""Compile actual FQueue with instrumented portable UE-container adapters."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
SOURCE=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
CORE=r"""
#pragma once
#include <algorithm>
#include <cassert>
#define checkSlow(X) assert(X)
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
using uint8=uint8_t; using uint32=uint32_t; using uint64=uint64_t; using int32=int32_t; using int64=int64_t;
template<class T> auto&& MoveTemp(T& Value){return std::move(Value);}
struct FIntVector { int X=0,Y=0,Z=0; bool operator==(const FIntVector& V)const{return X==V.X&&Y==V.Y&&Z==V.Z;} };
struct FMath { template<class T> static T Min(T A,T B){return std::min(A,B);} };
enum class EAllowShrinking { No };
enum class ESPMode {ThreadSafe};
template<class T,ESPMode Mode> using TSharedPtr=std::shared_ptr<T>;
template<class T>struct TAtomic{T Value;explicit TAtomic(T V):Value(V){}void Store(T V){Value=V;} T Load()const{return Value;}};
template<class X> using TFunctionRef=std::function<X>;
template<class K,class V> struct TPair {K Key;V Value;};
template<class T> class TArray {
 std::vector<T> V;
public:
 TArray()=default; TArray(const TArray&)=default; TArray(TArray&&)=default;
 TArray& operator=(const TArray&)=default;TArray& operator=(TArray&&)=default;
 int32 Num()const{return int32(V.size());} bool IsEmpty()const{return V.empty();}
 void Add(T A){V.push_back(std::move(A));}
 void Append(const T* Data,int32 N){V.insert(V.end(),Data,Data+N);}
 T* GetData(){return V.data();} const T* GetData()const{return V.data();}
 void Reset(){V.clear();}
 auto begin(){return V.begin();}auto end(){return V.end();}
 auto begin()const{return V.begin();}auto end()const{return V.end();}
 T& operator[](int32 I){return V.at(I);}const T& operator[](int32 I)const{return V.at(I);}
 void RemoveAtSwap(int32 I,EAllowShrinking){if(I!=Num()-1)V[I]=std::move(V.back());V.pop_back();}
};
template<class K,class V> class TMap {
 std::vector<TPair<K,V>> Items;
public:
 V* Find(const K& Key){for(auto& P:Items)if(P.Key==Key)return &P.Value;return nullptr;}
 const V* Find(const K& Key)const{for(auto& P:Items)if(P.Key==Key)return &P.Value;return nullptr;}
 bool Contains(const K& Key)const{return Find(Key)!=nullptr;}
 V& FindChecked(const K& Key){auto* P=Find(Key);assert(P);return *P;}
 const V& FindChecked(const K& Key)const{auto* P=Find(Key);assert(P);return *P;}
 void Add(const K& Key,V Value){if(auto* P=Find(Key))*P=std::move(Value);else Items.push_back({Key,std::move(Value)});}
 bool Remove(const K& Key){
  auto It=std::find_if(Items.begin(),Items.end(),[&](const auto& P){return P.Key==Key;});
  if(It==Items.end())return false;
  Items.erase(It);return true;
 }
 bool RemoveAndCopyValue(const K& Key,V& Out){auto* P=Find(Key);if(!P)return false;Out=std::move(*P);return Remove(Key);}
 int32 Num()const{return int32(Items.size());}bool IsEmpty()const{return Items.empty();}
 void Reset(){Items.clear();}
 auto begin(){return Items.begin();}auto end(){return Items.end();}
 auto begin()const{return Items.begin();}auto end()const{return Items.end();}
 class Iterator{
  TMap& M; size_t I=0;bool Removed=false;
 public:
  explicit Iterator(TMap& X):M(X){}
  explicit operator bool()const{return I<M.Items.size();}
  void operator++(){if(!Removed)++I;Removed=false;}
  const K& Key()const{return M.Items.at(I).Key;}
  V& Value(){return M.Items.at(I).Value;}
  void RemoveCurrent(){M.Items.erase(M.Items.begin()+I);Removed=true;}
 };
 Iterator CreateIterator(){return Iterator(*this);}
};
template<class K> class TSet {
 std::vector<K> Items;
public:
 bool Contains(const K& V)const{return std::find(Items.begin(),Items.end(),V)!=Items.end();}
 void Add(const K& V){if(!Contains(V))Items.push_back(V);}
 void Remove(const K& V){auto I=std::find(Items.begin(),Items.end(),V);if(I!=Items.end())Items.erase(I);}
 int32 Num()const{return int32(Items.size());}bool IsEmpty()const{return Items.empty();}
 void Reset(){Items.clear();}
 auto begin()const{return Items.begin();}auto end()const{return Items.end();}
 class Iterator{
  TSet& M;size_t I=0;bool Removed=false;
 public:
  explicit Iterator(TSet& X):M(X){}
  explicit operator bool()const{return I<M.Items.size();}
  void operator++(){if(!Removed)++I;Removed=false;}
  const K& operator*()const{return M.Items.at(I);}
  void RemoveCurrent(){M.Items.erase(M.Items.begin()+I);Removed=true;}
 };
 Iterator CreateIterator(){return Iterator(*this);}
};
"""
FUTURE=r"""
#pragma once
#include "CoreMinimal.h"
template<class T> class TFuture {
public:
 struct FState { bool Ready=false; int Consumed=0; T Value{}; };
 std::shared_ptr<FState> State;
 TFuture()=default;
 explicit TFuture(std::shared_ptr<FState> S):State(std::move(S)){}
 TFuture(const TFuture&)=delete;TFuture(TFuture&&)=default;TFuture& operator=(TFuture&&)=default;
 bool IsReady()const{return State&&State->Ready;}
 T Consume(){assert(IsReady());++State->Consumed;return MoveTemp(State->Value);}
};
"""
HARNESS=r"""
#include "BridgeNearTerrainQueue.h"
using namespace BridgeNearTerrain;
using namespace std;
const FIntVector A{1,2,3},B{4,5,6},C{7,8,9};
FPendingSection Descriptor(uint64 Token,uint32 Offset=100) {return {Token,Offset,20,20,false,1.0,{},{}};}
FStagedTerrainSection Staged(uint64 Token){FStagedTerrainSection V{};V.Token=Token;return V;}
template<class K> TSet<K> Set(std::initializer_list<K> Items){TSet<K> R;for(const auto& I:Items)R.Add(I);return R;}
int main(int argc,char** argv) {
 FQueue Q;
 if(argc>1){
   Q.AddPending(A,Descriptor(99));
   uint64 Revision=Q.NextRevision();
   Q.MarkDispatched(A,Revision);
   auto Flag=make_shared<TAtomic<bool>>(false);
   auto State=make_shared<TFuture<FDecodedTerrainSection>::FState>();
   Q.AddJob({A,Revision,99,40,true,1.0,{},Flag,TFuture<FDecodedTerrainSection>(State)});
   std::string Mode=argv[1];
   State->Ready=Mode!="notready";
   if(Mode=="stale") Q.ClearActiveAndRemovals();
   if(Mode=="replacement") Q.AddPending(A,Descriptor(100));
   FDecodedTerrainSection Out;
   Out.DecodeStart=7654;
   assert(!Q.TryConsumeForHarvest(0,Out));
   assert(State->Consumed==0 && Out.DecodeStart==7654);
   return 0;
 }
 vector<uint64> Marks, Releases, Commits, Drops;
 auto Mark=[&](const FBridgePerfCommand::FStamp&,uint64 T){Marks.push_back(T);};
 auto Release=[&](uint64 T){Releases.push_back(T);};
 auto Cancel=[&](const FIntVector& V){Q.CancelSection(V,Mark,Release);};
 auto Superseded=[&](const FStagedTerrainSection& S){Marks.push_back(S.Token);};
 auto Begin=[](int32 N){assert(N>0);};
 auto Commit=[&](const FIntVector& V,FStagedTerrainSection&& S,uint64){Q.RemoveRemoval(V);Commits.push_back(S.Token);};
 auto Drop=[&](const FStagedTerrainSection& S,uint64){Drops.push_back(S.Token);};
 auto Stage=[](int32 Ready,int32 Members){assert(Ready>0&&Ready<=Members);};
 // Attached descriptors own a lease until release; detached descriptors
 // consume byte budget but no mapping range.
 assert(Q.CanReceiveLease(100,40,1));
 Q.AddPending(A,Descriptor(1));
 assert(!Q.CanReceiveLease(139,2,8));
 assert(Q.CanReceiveLease(140,2,8));
 assert(!Q.CanReceiveLease(140,2,1));
 Cancel(A);assert((Marks==vector<uint64>{1}));assert((Releases==vector<uint64>{1}));
 uint8 Bytes[40]{};Bytes[5]=93;auto P=Descriptor(2);
 assert(Q.CanDetach(40,1)); Q.DetachPayload(P,Bytes,40); Q.AddPending(A,MoveTemp(P));
 assert(Q.GetOwnedBytes()==40&&Q.CanReceiveLease(100,40,1));
 assert(!Q.CanDetach(uint32(FQueue::MaxOwnedBytes),1));
 auto Payload=Q.MoveDetachedPayload(A);
 assert(Payload.Num()==40&&Payload[5]==93&&Q.GetOwnedBytes()==0);
 uint64 R=Q.NextRevision();Q.MarkDispatched(A,R);
 auto CancelFlag=make_shared<TAtomic<bool>>(false);
 auto AsyncState=make_shared<TFuture<FDecodedTerrainSection>::FState>();
 Q.AddJob({A,R,2,40,true,2.0,{},CancelFlag,TFuture<FDecodedTerrainSection>(AsyncState)});
 assert(Q.IsCurrent(A,R));assert(Q.ShouldLateHarvest(2.0));
 Cancel(A);assert(CancelFlag->Load()&&!Q.IsCurrent(A,R)&&Q.HasJobs());
 assert((Marks==vector<uint64>{1,2})&&(Releases==vector<uint64>{1}));
 // Same coordinate replacement remains current; old ready future can't
 // invalidate its newer revision. Old job may finish after cancellation.
 Q.AddPending(A,Descriptor(3));
 uint64 R2=Q.NextRevision();assert(R2>R);
 Q.MarkDispatched(A,R2);
 AsyncState->Ready=true;
 assert(!Q.IsCurrent(A,R)&&Q.IsCurrent(A,R2));
 assert(Q.ClassifyForHarvest(0)==FQueue::EHarvestAdmission::Stale);
 assert(AsyncState->Consumed==0);
 Q.RemoveJob(0);assert(Q.IsCurrent(A,R2));
 auto NewState=make_shared<TFuture<FDecodedTerrainSection>::FState>();
 NewState->Ready=true;NewState->Value.DecodeStart=4321;
 Q.AddJob({A,R2,3,40,true,2.0,{},make_shared<TAtomic<bool>>(false),TFuture<FDecodedTerrainSection>(NewState)});
 assert(Q.ClassifyForHarvest(0)==FQueue::EHarvestAdmission::Current);
 FDecodedTerrainSection Result;
 assert(Q.TryConsumeForHarvest(0,Result));
 assert(Result.DecodeStart==4321&&!Q.IsCurrent(A,R2)&&NewState->Consumed==1);
 assert(!Q.TryConsumeForHarvest(0,Result)&&NewState->Consumed==1);
 Q.RemoveJob(0);
 // A ready current revision with a pending replacement is retired without
 // consuming its result; an unrelated coordinate remains current.
 Q.AddPending(A,Descriptor(31));
 const uint64 Replaced=Q.NextRevision();Q.MarkDispatched(A,Replaced);
 auto ReplaceState=make_shared<TFuture<FDecodedTerrainSection>::FState>();
 Q.AddJob({A,Replaced,31,40,true,2.0,{},nullptr,TFuture<FDecodedTerrainSection>(ReplaceState)});
 const uint64 Neighbor=Q.NextRevision();Q.MarkDispatched(B,Neighbor);
 Q.AddPending(A,Descriptor(32));
 assert(Q.ClassifyForHarvest(0)==FQueue::EHarvestAdmission::Waiting);
 assert(Q.IsCurrent(A,Replaced)&&Q.IsCurrent(B,Neighbor));
 ReplaceState->Ready=true;
 assert(Q.ClassifyForHarvest(0)==FQueue::EHarvestAdmission::Stale);
 assert(!Q.IsCurrent(A,Replaced)&&Q.IsCurrent(B,Neighbor)&&Q.HasPending(A));
 assert(!Q.TryConsumeForHarvest(0,Result)&&ReplaceState->Consumed==0);
 Q.RemoveJob(0);
 Q.ClearActiveAndRemovals();
 Q.MarkDispatched(A,Q.NextRevision()); // drop synthetic replacement, no attached lease in this fixture
 Q.ClearActiveAndRemovals();
 // Both removal policies: single-pass keep/take and repeated first.
 Q.AddRemoval(A);Q.AddRemoval(B);Q.AddRemoval(C);
 Q.VisitRemovals([&](const FIntVector& V){return V==B?FQueue::ERemovalVisit::Take:FQueue::ERemovalVisit::Keep;});
 assert(Q.RemovalCount()==2);
 auto First=Q.TakeFirstRemoval();assert(First==A);assert(Q.TakeFirstRemoval()==C);
 // Manifest merge preserves untouched staged sibling, drops overlap.
 Q.AdvanceEditClock(1.0);
 Q.MergeManifest(1,Set<FIntVector>({A,B}),Set<uint64>({}),Cancel,Superseded,Begin);
 assert(Q.IsKnownManifest(1)&&Q.IsNewManifest(2)&&!Q.IsKnownManifest(0));
 Q.StageEdit(A,1,Staged(10),Stage);Q.StageEdit(B,1,Staged(11),Stage);
 assert(Q.HasReadyEditGroup());
 Q.AdvanceEditClock(1.1);
 Q.MergeManifest(2,Set<FIntVector>({B,C}),Set<uint64>({1}),Cancel,Superseded,Begin);
 assert(Q.FindEdit(A)->ExpectedBatch==1&&Q.FindEdit(A)->CommitBatch==2);
 assert(Q.FindEdit(B)->ExpectedBatch==2&&Q.FindEdit(C)->CommitBatch==2);
 assert(Marks.back()==11&&!Q.HasReadyEditGroup()&&Q.GetPendingSectionCount()==3);
 Q.StageEdit(B,2,Staged(12),Stage);
 // Frozen photo time doesn't permit incomplete group to timeout.
 Q.SetEditClockPaused(true);Q.AdvanceEditClock(10.0);
 Q.VisitReadyBatches([](uint64,const FTerrainEditBatch&,bool,double){assert(false);return false;},Commit);
 assert(Commits.empty());
 Q.SetEditClockPaused(false);Q.AdvanceEditClock(10.25);
 assert(Q.HasReadyEditGroup());
 // Budget rejection must not mutate staged data.
 Q.VisitReadyBatches([](uint64 Id,const FTerrainEditBatch& Batch,bool Complete,double){
   assert(Id==2&&!Complete&&Batch.Staged.Num()==2&&Batch.Members.Num()==3);return false;
 },Commit);
 assert(Commits.empty()&&Q.BatchCount()==1);
 Q.VisitReadyBatches([](uint64,const FTerrainEditBatch&,bool,double){return true;},Commit);
 assert((Commits==vector<uint64>{10,12}));
 assert(!Q.FindEdit(A)&&!Q.FindEdit(B)&&Q.FindEdit(C)->CommitBatch==0&&Q.FindEdit(C)->ExpectedBatch==2);
 assert(Q.BatchCount()==0);
 // Replace/drop removes staging and keeps the original version semantics.
 Q.MergeManifest(3,Set<FIntVector>({C}),Set<uint64>({}),Cancel,Superseded,Begin);
 Q.StageEdit(C,3,Staged(13),Stage);Q.ReplaceEdit(C,0,Superseded);
 assert(Marks.back()==13&&Q.FindEdit(C)->ExpectedBatch==0&&Q.FindEdit(C)->CommitBatch==3);
 Q.StageEdit(C,3,Staged(14),Stage);Q.DropEdit(C,Drop);
 assert((Drops==vector<uint64>{14})&&Q.BatchCount()==0&&!Q.HasEdit(C));
 // Clear cancels active jobs but doesn't consume them; attached lease alone
 // returned. Revision allocator must NOT reset after scene clear.
 Q.AddPending(A,Descriptor(20));
 auto P2=Descriptor(21);Q.DetachPayload(P2,Bytes,40);Q.AddPending(B,MoveTemp(P2));
 uint64 R3=Q.NextRevision();Q.MarkDispatched(C,R3);
 auto Flag2=make_shared<TAtomic<bool>>(false);
 auto State2=make_shared<TFuture<FDecodedTerrainSection>::FState>();
 Q.AddJob({C,R3,19,40,false,1.0,{},Flag2,TFuture<FDecodedTerrainSection>(State2)});
 Q.RecordCommit(true);Q.RecordCommit(true);Q.RecordCommit(true);Q.RecordCommit(true);
 assert(Q.GetConsecutiveUrgentCommits()==3);
 Q.AddRemoval(B);
 Q.ClearPending(Release);
 assert((Releases==vector<uint64>{1,20})&&Q.GetOwnedBytes()==0&&Flag2->Load()&&Q.HasJobs());
 assert(Q.IsCurrent(C,R3)&&Q.RemovalCount()==1&&Q.GetConsecutiveUrgentCommits()==0);
 assert(Q.IsNewManifest(1));
 Q.ClearActiveAndRemovals();
 assert(!Q.IsCurrent(C,R3)&&Q.RemovalCount()==0&&Q.NextRevision()>R3);
 State2->Ready=true;
 assert(Q.ClassifyForHarvest(0)==FQueue::EHarvestAdmission::Stale);
 assert(State2->Consumed==0);
 Q.RemoveJob(0);
 assert(!Q.HasJobs()&&Q.GetPendingSectionCount()==0);
}
"""


class NearTerrainQueueTests(unittest.TestCase):
    def test_actual_queue_compile_run(self):
        compiler=os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if not compiler:self.skipTest("No portable C++ compiler")
        with tempfile.TemporaryDirectory(prefix="near-queue-") as temp:
            d=Path(temp)
            for name in ("BridgeNearTerrainQueue.h","BridgeNearTerrainQueue.cpp"):
                shutil.copyfile(SOURCE/name,d/name)
            for n in ("Async","Templates","ProfilingDebugging"):(d/n).mkdir()
            files={"CoreMinimal.h":CORE,"Async/Future.h":FUTURE,
                   "Templates/Function.h":'#pragma once\n#include "CoreMinimal.h"\n',
                   "ProfilingDebugging/CpuProfilerTrace.h":'#pragma once\n#define TRACE_CPUPROFILER_EVENT_SCOPE(X) ((void)0)\n',
                   "BridgePerfCommand.h":'#pragma once\n#include "CoreMinimal.h"\nstruct FBridgePerfCommand {struct FStamp {uint64 Counter=0;};};\n',
                   "BridgeWire.h":'#pragma once\nnamespace BridgeWire {struct FSectionLight {}; }\n',
                   "McTerrainRegionComponent.h":'#pragma once\nnamespace McTerrain {struct FSectionData {}; }\n',
                   "harness.cpp":HARNESS}
            for n,v in files.items():(d/n).write_text(v)
            cmd=[compiler,"-std=c++17","-Wall","-Wextra","-Werror","-I",str(d),
                 str(d/"BridgeNearTerrainQueue.cpp"),str(d/"harness.cpp"),"-o",str(d/"h")]
            r=subprocess.run(cmd,capture_output=True,text=True,timeout=30)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
            r=subprocess.run([str(d/"h")],capture_output=True,text=True,timeout=15)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
            for mode in ("stale","replacement","notready"):
                bad=subprocess.run([str(d/"h"),mode],cwd=d,capture_output=True,text=True,timeout=15)
                self.assertEqual(bad.returncode,0,mode+bad.stdout+bad.stderr)

    def test_actual_worker_and_retirement_entrypoints(self):
        mesher=(SOURCE/"BridgeMesher.cpp").read_text()
        viewer=(SOURCE/"BridgeViewer.cpp").read_text()
        owner=(SOURCE/"BridgeNearTerrainQueue.cpp").read_text()
        header=(SOURCE/"BridgeViewer.h").read_text()
        self.assertIn("BridgeNearTerrain::FQueue NearTerrainQueue;",header)
        self.assertNotRegex(header,r"\b(?:OwnedTerrainBytes|DecodingSections|DecodeJobs|TerrainEditBatches|SectionEdits|NextDecodeRevision)\b")
        def ordered(text,anchors):
            pos=0
            for a in anchors: pos=text.index(a,pos)+len(a)
        ordered(mesher[mesher.index("bool ABridgeViewer::ApplyTerrainShm"):],
                ["TerrainShm.Resolve","CanReceiveLease(Offset, BodyBytes","Lights.U32() != SceneState.Serial()",
                 "TerrainLeaseBook.RecordAcceptedToken(Token)","NearTerrainQueue.CanDetach",
                 "NearTerrainQueue.DetachPayload","ReleaseTerrainLease(Token)","NearTerrainQueue.AddPending"])
        ordered(mesher[mesher.index("bool ABridgeViewer::DispatchTerrainDecode"):],
                ["TerrainShm.Resolve","MoveDetachedPayload","ReleaseTerrainLease(Token)","MarkDispatched",
                 "AsyncPool","Payload = MoveTemp(Payload)","DecodeSection("])
        ordered(mesher[mesher.index("while (NearTerrainQueue.HasJobs()"):],
                ["NearTerrainQueue.ClassifyForHarvest","EHarvestAdmission::Waiting","EHarvestAdmission::Stale",
                 "NearTerrainQueue.RemoveJob(Stale)","JobForHarvest","TryConsumeForHarvest",
                 "Decoded.bLightsValid","Data.bValid","StageEdit","NearTerrainQueue.RemoveJob(Selected)"])
        ordered(owner[owner.index("FQueue::EHarvestAdmission FQueue::ClassifyForHarvest"):],
                ["Job.Result.IsReady()","IsCurrent(Job.Section, Job.Revision)","HasPending(Job.Section)",
                 "DecodingSections.Remove(Job.Section)","EHarvestAdmission::Stale"])
        ordered(owner[owner.index("bool FQueue::TryConsumeForHarvest"):],
                ["IsCurrent(Job.Section, Job.Revision)","HasPending(Job.Section)","Job.Result.IsReady()",
                 "return false;","DecodingSections.Remove(Job.Section)","Job.Result.Consume()"])
        self.assertNotIn("NearTerrainQueue.RemoveDecoding",mesher)
        ordered(viewer[viewer.index("void ABridgeViewer::ClearTerrain"):],
                ["ClearPendingSections()","NearTerrainQueue.ClearActiveAndRemovals()"])
        ordered(owner[owner.index("void FQueue::ClearPending"):],
                ["OwnedPayload.IsEmpty()","PendingSections.Reset()","OwnedTerrainBytes = 0",
                 "Job.Cancelled->Store(true)","TerrainEditBatches.Reset()","SectionEdits.Reset()"])
        self.assertIn("TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CommitEditBatch);",owner)
        self.assertIn("NearTerrainQueue.TakeFirstRemoval()",mesher)
        self.assertIn("NearTerrainQueue.ShouldLateHarvest(FrameStart)",viewer)

if __name__=="__main__":unittest.main()
