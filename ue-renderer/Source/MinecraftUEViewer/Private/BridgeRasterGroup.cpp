#include "BridgeRasterGroup.h"

#include "BridgeRasterCommon.h"
#include "BridgeRasterFloodfill.h"
#include "BridgeRasterIndirect.h"
#include "BridgeRasterVolumetrics.h"

FBridgeRasterGroup::FBridgeRasterGroup() = default;
FBridgeRasterGroup::~FBridgeRasterGroup() = default;

void FBridgeRasterGroup::Initialize(UWorld* World)
{
    // BeginPlay initializes once. Overlapping owners would register a second
    // set of view extensions before the original owners are released.
    checkSlow(World && !HasAny() && !SharedState.IsValid());
    SharedState = MakeShared<BridgeRaster::FSharedRenderState>();
    Floodfill = MakeUnique<FBridgeRasterFloodfill>(World, SharedState.ToSharedRef());
    Indirect = MakeUnique<FBridgeRasterIndirect>(World, SharedState.ToSharedRef());
    Volumetrics = MakeUnique<FBridgeRasterVolumetrics>(World, SharedState.ToSharedRef());
}

void FBridgeRasterGroup::Shutdown()
{
    Volumetrics.Reset();
    Indirect.Reset();
    Floodfill.Reset();
    SharedState.Reset();
}

void FBridgeRasterGroup::Reset()
{
    if (Floodfill) Floodfill->Reset();
    if (Indirect) Indirect->Reset();
    if (Volumetrics) Volumetrics->Reset();
}

bool FBridgeRasterGroup::HasAny() const
{
    return Floodfill || Indirect || Volumetrics;
}

bool FBridgeRasterGroup::HasFloodfill() const
{
    return Floodfill.IsValid();
}

void FBridgeRasterGroup::UpdateFrame(const BridgeRaster::FFrameContext& Frame)
{
    if (Floodfill) Floodfill->UpdateFrame(Frame);
    if (Indirect) Indirect->UpdateFrame(Frame);
    if (Volumetrics) Volumetrics->UpdateFrame(Frame);
}

void FBridgeRasterGroup::CommitSection(
    const FIntVector& Section,
    const McTerrain::FSectionVoxelOpacity* Opacity,
    TConstArrayView<BridgeWire::FSectionLight> Lights,
    TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes)
{
    if (Floodfill) Floodfill->CommitSection(Section, Opacity, Lights, GlassVolumes);
}

void FBridgeRasterGroup::UpdateSectionGlass(
    const FIntVector& Section,
    TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes)
{
    if (Floodfill) Floodfill->UpdateSectionGlass(Section, GlassVolumes);
}

void FBridgeRasterGroup::DropColumn(const FIntPoint& Column)
{
    if (Floodfill) Floodfill->DropColumn(Column);
}

void FBridgeRasterGroup::DropSection(const FIntVector& Section)
{
    if (Floodfill) Floodfill->DropSection(Section);
}

bool FBridgeRasterGroup::UpdateMaterialParameterHash(uint32 Hash)
{
    if (LastMaterialParameterHash == Hash)
    {
        return false;
    }
    LastMaterialParameterHash = Hash;
    return true;
}

void FBridgeRasterGroup::ResetMaterialParameterHistory()
{
    LastMaterialParameterHash = MAX_uint32;
}

uint32 FBridgeRasterGroup::NextFrameCounter()
{
    return ++FrameCounter;
}
