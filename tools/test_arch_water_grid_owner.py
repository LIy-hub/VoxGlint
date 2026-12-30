"""Static scene-local grid ownership constraints; not native/UHT/GPU acceptance."""
from pathlib import Path
import unittest
import re

ROOT=Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
def read(name): return (ROOT/name).read_text(encoding="utf8")
def body(s,signature):
    start=s.index("{",s.index(signature));depth=1
    for i in range(start+1,len(s)):
        if s[i]=="{":depth+=1
        if s[i]=="}":depth-=1
        if depth==0:return s[start+1:i]
    raise ValueError(signature)
def order(s,*tokens):
    at=-1
    for token in tokens:at=s.index(token,at+1)
class WaterGridBoundaryTests(unittest.TestCase):
    def test_gc_and_no_raw_host_storage(self):
        h=read("BridgeWaterGridOwner.h")
        order(h,"USTRUCT()","struct FBridgeWaterGridOwner","GENERATED_BODY()","private:")
        for name in ("WaterGridTexture","WaterFieldTexture","WaterSurfaceTexture","RippleTopologyTexture","WaterFlowTexture"):
            self.assertRegex(h,r"UPROPERTY\(Transient\)\s+TObjectPtr<UTexture2D> "+name+r";")
        self.assertRegex(read("BridgeViewer.h"),r"UPROPERTY\(Transient\)\s+FBridgeWaterGridOwner WaterGrid;")
        self.assertIn("const BridgeFluid::FTopology& Topology() const { return FluidTopology; }",h)
        self.assertIn("BridgeFluid::FTopology FluidTopology;",h[h.index("private:"):])
        for n in ("BridgeViewer.h","BridgeViewer.cpp","BridgeEnvironment.cpp","BridgeMesher.cpp","BridgeWaterInteractions.h",
                  "BridgeWaterInteractions.cpp","BridgeFluidHabitat.cpp","BridgeOfflineClipmap.cpp","BridgeWeatherRead.cpp"):
            src=read(n)
            self.assertNotRegex(src,r"\b(?:ChunkWaterData|DirtyWaterChunks|WaterGridOrigin|bWaterGridReady|WaterGridRevision|WaterShadowGridRevision|WaterGridCache|WaterGridTexture|WaterFieldTexture|WaterSurfaceTexture|WaterFlowTexture|RippleTopologyTexture)\b")
            if n=="BridgeWaterInteractions.cpp":
                # Update borrows the grid's const topology. No host-owned copy or access to its backing maps.
                update=body(src,"void FBridgeWaterInteractions::Update(")
                binding="const auto& FluidTopology = WaterGrid.Topology();"
                self.assertEqual(update.count(binding),1)
                before,after=update.split(binding)
                self.assertNotRegex(before,r"\bFluidTopology\b")
                self.assertNotRegex(after,r"\bFluidTopology\b(?!\.(?:bLinked\b|ProfileMode\b|(?:AcceptsWaves|Get)\())")
                src=src.replace(update,"",1)
            self.assertNotRegex(src,r"\bFluidTopology\b")
        self.assertNotRegex(h+read("BridgeWaterGrid.cpp"),r"\bABridgeViewer\b|BridgeViewer\.h")
    def test_wire_admission_and_atomic_chunk_mutation(self):
        source=read("BridgeWaterGrid.cpp")
        recv=body(source,"bool FBridgeWaterGridOwner::ReceiveChunk(")
        order(recv,"Size != ChunkWaterGridBytes","Reader.U32()","Scene != SceneSerial || Height == 0",
              "Cells.SetNumUninitialized(256)","Cell = Reader.U32()","FixedHeight(Cell) > Height * 64",
              "ChunkWaterData.Find(Chunk)","ChunkWaterData.Num() >= MaxChunks","*Previous == Cells",
              "ChunkWaterData.Remove(Chunk)","DirtyWaterChunks.Add(Chunk)",
              "ChunkWaterData.Add(Chunk, MoveTemp(Cells))","DirtyWaterChunks.Add(Chunk)")
        dispatch=body(read("BridgeViewer.cpp"),"bool ABridgeViewer::ApplyFrame(")
        self.assertIn("case BridgeWire::EMessage::ChunkWaterGrid: return ApplyChunkWaterGrid(Reader, Size);",dispatch)
        self.assertIn("case BridgeWire::EMessage::ChunkWaterHabitat: return ApplyChunkWaterHabitat(Reader, Size);",dispatch)
        habitat=read("BridgeFluidHabitat.cpp")
        order(body(habitat,"bool ABridgeViewer::ApplyChunkWaterGrid("),"FIntPoint Updated;",
              "if (!WaterGrid.ReceiveChunk(Reader, Size, SceneState.Serial(), Height, &Updated)) return false;",
              "if (bSceneFluidHabitat) FluidHabitat.DropChunk(Updated);","return true;")
        order(body(habitat,"bool ABridgeViewer::ApplyChunkWaterHabitat("),
              "if (!Tile.Decode(Reader.Data,Size,Bytes)) return false;",
              "if (!ApplyChunkWaterGrid(Grid,Bytes)) return false;","FluidHabitat.Replace({X,Z},MoveTemp(Tile));")
        self.assertIn("WaterGrid.DropChunk(Column, Height / 16)",read("BridgeMesher.cpp"))
    def test_reset_publication_and_upload_ownership(self):
        source=read("BridgeWaterGrid.cpp")
        reset=body(source,"void FBridgeWaterGridOwner::Reset(")
        order(reset,"ChunkWaterData.Reset()","DirtyWaterChunks.Reset()","bWaterGridReady = false","WaterGridCache = {}",
              "++WaterGridRevision","++WaterShadowGridRevision","WaterGridOrigin = FIntPoint::ZeroValue")
        update=body(source,"void FBridgeWaterGridOwner::Update(")
        order(update,"CameraFrames == 0","!WaterGridTexture->GetResource()","bWaterGridReady = false","WaterGridCache.Reset()",
              "DirtyWaterChunks.Reset();","WaterGridOrigin = Origin;","bWaterGridReady = true;","++WaterGridRevision",
              "if (bMoved) ++WaterShadowGridRevision","MoveWindow(","UploadChanged(","Swap(WaterGridCache.Current, WaterGridCache.Next)",
              "BuildWaterFields(","ShadowLayerPatchChanged(","++WaterShadowGridRevision","Upload(*WaterGridTexture",
              "Upload(*WaterFieldTexture","Upload(*WaterSurfaceTexture")
        upload=body(source,"void Upload(UTexture2D& Texture")
        order(upload,"new TArray<FColor>(MoveTemp(Colors))","new FUpdateTextureRegion2D","Texture.UpdateTextureRegions",
              "[Pixels]","delete Pixels","delete Updated")
    def test_flow_revisions_belong_to_grid(self):
        grid=read("BridgeWaterGrid.cpp")
        flow=read("BridgeWaterFlow.cpp")
        order(body(grid,"bool FBridgeWaterGridOwner::ReceiveChunk("),
              "BridgeFluid::FChunk Snapshot;",
              "if (bSceneFluidTopology && !Snapshot.Decode(Reader, Size - ChunkWaterGridBytes, Cells, Height, FluidTopology.bLinked)) return false;",
              "if (Updated) *Updated = Chunk;", "const auto* Old = FluidTopology.Chunks.Find(Chunk);",
              "if (Previous && *Previous == Cells && (Old ? *Old == Snapshot : Snapshot.Top.IsEmpty())) return true;",
              "if (Snapshot.Top.IsEmpty()) FluidTopology.Chunks.Remove(Chunk);",
              "else FluidTopology.Chunks.Add(Chunk, MoveTemp(Snapshot));")
        order(body(grid,"void FBridgeWaterGridOwner::Reset("),
              "FluidTopology.Committed.Reset()", "ReleaseWaterFlow(WaterMaterial)", "FluidTopology.bLinked = false")
        order(body(flow,"void FBridgeWaterGridOwner::ReleaseWaterFlow("),
              "WaterFlowMode", "RestoreTexture", "WaterFlowTexture = nullptr", "FluidTopology.Flow.Reset()", "FluidTopology.Faces.Empty()")
        order(body(flow,"void FBridgeWaterGridOwner::RefreshFlowFaces("),
              "Regions.FindRegion(", "FluidTopology.Committed.FindRef(Key)", "Region->ResidentWater(")
        order(body(read("BridgeMesher.cpp"),"bool ABridgeViewer::UploadPendingSections("),
              "WaterGrid.CommitSection(Section, Staged.Token);", "FBox AbsoluteBounds(ForceInit);",
              "AbsoluteBounds = FBox(Windows).ShiftBy(RegionOrigin);",
              "GlassLighting.CommitDeferredSection(Section, AbsoluteBounds);", "WaterGrid.RemoveSection(Section);")
    def test_foam_history_and_published_grid(self):
        grid=read("BridgeWaterGrid.cpp")
        order(body(grid,"bool FBridgeWaterGridOwner::ReceiveChunk("),
              "*Old == Snapshot", "if (!Snapshot.Top.IsEmpty())", "FluidTopology.AdvanceHistory(DirtyWaterChunks);",
              "Snapshot.MatchHistory(Old,FluidTopology.HistorySerial);", "FluidTopology.Chunks.Add(Chunk, MoveTemp(Snapshot));")
        order(body(grid,"void FBridgeWaterGridOwner::BindRippleGrid("),
              "Frame.bResetHistory |= FluidTopology.bClearHistory", "FluidTopology.bClearHistory = false",
              "Frame.TransportGroup = BridgeFluid::FTopology::WaterGroup", "if (bWaterGridReady)",
              "Frame.Topology = RippleTopologyTexture.Get()", "WaterFlowTexture->GetResource()", "Frame.Transport =",
              "Frame.Flow = WaterFlowTexture.Get()")
    def test_read_and_material_stages(self):
        env=read("BridgeEnvironment.cpp")
        order(env,"WaterGrid.Update(CameraPose.Position()","WaterOptics->UpdateCamera(","WaterGrid.ReadSunGeometry(",
              "Sun.Direction = WeatherSim.SunDirection;","Sun.Radiance =","WaterGrid.BindSunGrid(","WaterOptics->UpdateLighting(Sun)")
        self.assertIn("In.WaterGrid.BindMaterial(Material)",read("BridgeEnvironmentMaterials.cpp"))
        self.assertIn("WaterGrid.BindHandoff(NearWater, Mask)",read("BridgeOfflineClipmap.cpp"))
        inter=read("BridgeWaterInteractions.cpp")
        order(inter,"Frame.DeltaSeconds = Dt;","WaterGrid.BindRippleGrid(Frame)","LastRippleGridRevision != WaterGrid.Revision()")
        self.assertIn("WaterGrid.Column(Column)",read("BridgeWeatherRead.cpp"))
    def test_native_cases_authored(self):
        src=read("BridgeWaterGrid.cpp")
        self.assertIn("MinecraftUEViewer.SceneLifecycle.WaterGrid.Owner",src)
        self.assertIn("MinecraftUEViewer.SceneLifecycle.WaterGrid.DirectedFetch",src)
if __name__=="__main__":unittest.main()
