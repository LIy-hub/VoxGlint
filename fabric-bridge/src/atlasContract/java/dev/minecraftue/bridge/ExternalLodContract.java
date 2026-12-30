package dev.minecraftue.bridge;

import com.mojang.serialization.Lifecycle;
import dev.minecraftue.bridge.diag.JsonWriter;
import it.unimi.dsi.fastutil.longs.LongArrayList;
import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import it.unimi.dsi.fastutil.longs.LongList;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;
import net.minecraft.SharedConstants;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Holder;
import net.minecraft.core.MappedRegistry;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.Registries;
import net.minecraft.server.Bootstrap;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.LiquidBlock;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.phys.Vec3;
import net.minecraft.world.level.material.FluidState;
import net.minecraft.world.level.material.Fluid;
import net.minecraft.world.level.material.Fluids;

import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.LongPredicate;

final class ExternalLodContract {
    private static final VarHandle LONG = MethodHandles.byteBufferViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);
    private static final int RECORD_BYTES = 48;
    private static final long NONCE = 0x123456789abcdef0L;
    private static final long EXTERNAL_LOD = ControlSharedMemory.CAP_EXTERNAL_LOD_SHM;
    private static final long FLUID_CORNERS = ControlSharedMemory.CAP_EXTERNAL_LOD_FLUID_CORNERS;
    private static final byte DH_INHERITED = -1;
    private static final byte DH_UNGENERATED = 0;
    private static final byte DH_SURFACE = 5;

    public static void main(String[] args) throws Throwable {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        TestWorld.water(java.util.stream.Stream.of(Fluids.WATER,
                Blocks.WATER.defaultBlockState().setValue(LiquidBlock.LEVEL, 4).getFluidState().getType())
                .distinct().<Holder<Fluid>>map(Fluid::builtInRegistryHolder).toList());
        var segment = ByteBuffer.allocateDirect(ExternalLodRing.TOTAL_BYTES + 64)
                .alignedSlice(64).slice(0, ExternalLodRing.TOTAL_BYTES);
        checkHeader(segment);
        checkVoxyRawFeedback(segment);
        checkFluidCornerNegotiation(segment);
        checkVoxyModelNegotiation(segment);
        checkVoxy(segment, false);
        checkVoxy(segment, true);
        checkDh(segment, false);
        checkDh(segment, true);
        checkDhAirCeilings(segment);
        checkSpsc(segment);
        checkOwnership();
        checkMemoryPressure();
        checkConcurrentWriters();
        checkColdVoxyIngest();
        checkVoxyProjection();
        checkVoxyProjectionAccumulation();
        checkVoxyStrictRange();
        checkVoxyStrictScheduling();
        checkVoxyVisibleScheduling();
        checkVoxyCoverageScheduling();
        checkVoxyBasePriority();
        checkVoxyDirtyAdmission();
        checkVoxyFlight();
        checkVoxyResidency();
        checkVoxySoftChanges();
        checkVoxySpillPromotion();
        checkDhReadOrder();
        checkDhStrictReadOrder();
        checkDhCompletedReadOrder();
        checkDhBlockedReadProgress();
        checkDhInterruptedPages();
        checkWaterHeight();
        checkSettings(Path.of(args[0]));
        System.out.println("External LOD contract passed: VLOD ring, Voxy projected and strict coverage, DH columns, read fairness and interrupted page progress, dual light, water height, leases, ownership and persisted selection.");
    }

    private static void checkVoxyProjectionAccumulation() {
        var source = camera(0, 160, 32, 0, 70, 1920, 1080);
        var projection = VoxyLodProjection.update(null, source, 64);
        var original = projection;
        for (int x = 1; x <= 3; x++) {
            projection = VoxyLodProjection.update(projection, camera(x, 160, 32, 0, 70, 1920, 1080), 64);
            require(projection == original && projection.camera() == source, "Small Voxy motion moved the accepted anchor");
        }
        var translated = camera(4.1, 160, 32, 0, 70, 1920, 1080);
        projection = VoxyLodProjection.update(projection, translated, 64);
        require(projection != original && projection.camera() == translated, "Cumulative Voxy motion never refreshed projection");

        original = projection;
        for (double degrees : new double[]{0.65, 1.30, 1.95}) {
            projection = VoxyLodProjection.update(projection, yaw(translated, degrees, 0), 64);
            require(projection == original, "Small yaw should retain the accepted Voxy anchor");
        }
        var rotated = yaw(translated, 2.10, 0);
        projection = VoxyLodProjection.update(projection, rotated, 64);
        require(projection != original && projection.camera() == rotated, "Cumulative Voxy yaw never refreshed projection");

        var teleported = yaw(translated, 2.10, 1);
        original = projection;
        projection = VoxyLodProjection.update(projection, teleported, 64);
        require(projection != original && projection.camera() == teleported, "Voxy teleport must always replace the anchor");
        require(VoxyLodProjection.update(projection, teleported, 80) != projection, "Voxy threshold changes must refresh projection");
    }

    private static VoxyLodProjection.Camera yaw(VoxyLodProjection.Camera eye, double degrees, int teleport) {
        double angle = Math.toRadians(degrees);
        return new VoxyLodProjection.Camera(eye.scene(), teleport, eye.viewport(), eye.width(), eye.height(), eye.x(), eye.y(), eye.z(),
                (float) Math.cos(angle), 0, (float) Math.sin(angle), 0, 1, 0,
                eye.scaleX(), eye.scaleY(), eye.offsetX(), eye.offsetY());
    }

    private static void checkVoxyProjection() {
        // These keys and ancestors exist in the pinned release's QA overworld storage near x=6144.
        long leaf = VoxyLodProvider.position(0, 192, 4, 0);
        long parent = VoxyLodIndex.parent(leaf);
        var eye = camera(5632, 160, 32, 0, 70, 1920, 1080);
        var wide = camera(5632, 160, 32, 0, 110, 1920, 1080);
        var high = camera(5632, 1184, 32, -Math.atan2(1024, 544), 70, 1920, 1080);
        var normalProjection = new VoxyLodProjection(eye, 64);
        var wideProjection = new VoxyLodProjection(wide, 64);
        var highProjection = new VoxyLodProjection(high, 64);
        require(Math.abs(normalProjection.area(parent) - 9292.95816) < 0.01, "Voxy native 70-degree parent footprint");
        require(Math.abs(wideProjection.area(parent) - 2233.88653) < 0.01, "Voxy native 110-degree parent footprint");
        require(Math.abs(highProjection.area(parent) - 2501.51066) < 0.01, "Voxy elevated parent footprint");
        require(normalProjection.wants(leaf, 6144) && !wideProjection.wants(leaf, 6144) && !highProjection.wants(leaf, 6144),
                "Voxy exact parent split did not distinguish FOV or height");
        require(!normalProjection.wants(leaf, 511) && normalProjection.wants(leaf, 512), "Voxy XZ radius boundary");
        require(!VoxyLodIndex.within(leaf, 5632, -512, 600), "Voxy circular radius accepted a square corner");
        require(!new VoxyLodProjection(eye, 100).wants(leaf, 6144), "Voxy subdivision setting must affect the cut");
        require(!new VoxyLodProjection(camera(5632, 160, 32, 0, 70, 960, 540), 64).wants(leaf, 6144),
                "Voxy subdivision must use the negotiated pixel dimensions");
        require(!eye.sameView(wide) && !eye.sameView(high) && eye.sameView(camera(5632, 160, 32, 0, 70, 1920, 1080)),
                "Voxy camera publication must preserve stationary FOV or altitude changes");
        var away = new VoxyLodProjection(new VoxyLodProjection.Camera(1, 0, 1, 1920, 1080, 5632, 160, 32,
                -1, 0, 0, 0, 1, 0, eye.scaleX(), eye.scaleY(), 0, 0), 64);
        require(away.area(parent) < 0 && !away.wants(leaf, 6144), "Voxy must not refine a section behind the eye");

        long negative = VoxyLodProvider.position(0, 192, -1, -1);
        long negativeParent = VoxyLodIndex.parent(negative);
        require(VoxyLodProvider.detail(negativeParent) == 1 && VoxyLodProvider.y(negativeParent) == -1
                && VoxyLodProvider.z(negativeParent) == -1 && VoxyLodIndex.child(negativeParent, 6) == negative,
                "Voxy signed y/z or native xyz child bits were folded at a root boundary");
        long nativeNegative = VoxyLodProvider.position(0, 192, 4, -1);
        require(new VoxyLodProjection(camera(5632, 160, -32, 0, 70, 1920, 1080), 64).wants(nativeNegative, 6144),
                "Voxy negative-z database fixture was not selected at native detail");
        var index = new VoxyLodIndex();
        var fromDisk = new VoxyLodIndex();
        index.add(parent, false);
        fromDisk.add(leaf, true);
        fromDisk.add(negative, true);
        index.merge(fromDisk);
        require(index.presence(leaf) == ExternalLodEncoder.DB && index.presence(parent) != 0
                && index.presence(negativeParent) == 0 && index.children(negativeParent) == (1 << 6),
                "Voxy index must distinguish an observed section, an orphan path and an absent parent");
        index.forget(leaf);
        require(index.presence(leaf) == 0 && index.presence(parent) != 0 && index.children(parent) == 0,
                "Missing Voxy read must leave parent truth intact");
        index.trim(new VoxyLodIndex.Scope(0, 0, 500, -64, 320));
        require(index.size() == 0, "Voxy must release indexing outside the new column scope");
    }

    private static VoxyLodProjection.Camera camera(double x, double y, double z, double pitch, double fov, int width, int height) {
        float vertical = (float) (1 / Math.tan(Math.toRadians(fov) / 2));
        return new VoxyLodProjection.Camera(1, 0, 1, width, height, x, y, z,
                (float) Math.cos(pitch), (float) Math.sin(pitch), 0,
                (float) -Math.sin(pitch), (float) Math.cos(pitch), 0, vertical * height / width, vertical, 0, 0);
    }

    private static void checkVoxyStrictRange() {
        var projection = new VoxyLodProjection(camera(0, 160, 0, 0, 70, 1920, 1080), 64);
        for (int radius : new int[]{256, 512}) {
            var game = voxyView(0, radius, 0);
            var strict16 = voxyView(0, radius, 16);
            var strict8 = voxyView(0, radius, 8);
            var strict4 = voxyView(0, radius, 4);
            require(strict16.sameConfiguration(game, ExternalLodEncoder.VOXY)
                            && !strict8.sameConfiguration(strict16, ExternalLodEncoder.VOXY)
                            && !strict4.sameConfiguration(strict8, ExternalLodEncoder.VOXY)
                            && strict8.sameConfiguration(voxyView(192, radius, 8), ExternalLodEncoder.VOXY),
                    "Voxy opens a new epoch only when the effective strict tier changes, including entering stricter capture");

            var index = new VoxyLodIndex();
            long fine = VoxyLodProvider.position(2, -radius / 8, 0, 0);
            long coarse = VoxyLodIndex.parent(fine);
            long root = VoxyLodIndex.parent(coarse);
            index.add(root, true);
            index.add(coarse, true);
            index.add(fine, true);
            require(projection.area(root) < 0 && !projection.wants(fine, radius * 16),
                    "The complete native fixture lies behind the camera");
            int margin = ExternalLodProvider.View.MOVE_BLOCKS;
            require(VoxyLodProvider.baseRange(game, projection, index, root, margin)
                            && VoxyLodProvider.baseRange(strict16, projection, index, root, margin)
                            && VoxyLodProvider.baseRange(strict4, projection, index, root, margin),
                    "Keep the native coarse startup page across all capture settings");
            require(!VoxyLodProvider.baseRange(game, projection, index, coarse, margin)
                            && !VoxyLodProvider.baseRange(strict16, projection, index, coarse, margin)
                            && VoxyLodProvider.baseRange(strict8, projection, index, coarse, margin)
                            && VoxyLodProvider.strictDescend(strict8, projection, index, root, true)
                            && !VoxyLodProvider.strictDescend(strict16, projection, index, root, true),
                    "Eight-block pages can cover the far side of a strict circle without adding a Game Mode or max16 read");
            require(VoxyLodProvider.baseRange(strict4, projection, index, fine, margin)
                            && VoxyLodProvider.strictDescend(strict4, projection, index, coarse, true)
                            && !VoxyLodProvider.baseRange(strict8, projection, index, fine, margin),
                    "Four-block requests reach native far pages while eight-block requests can use their existing parent");
            index.forget(coarse);
            require(VoxyLodProvider.strictDescend(strict8, projection, index, coarse, false)
                            && VoxyLodProvider.baseRange(strict8, projection, index, fine, margin),
                    "A genuine finer section can fill a missing required native page");

            int limit = radius / 16;
            long side = VoxyLodProvider.position(3, limit + 1, 0, 0);
            long corner = VoxyLodProvider.position(3, limit - 1, 0, limit - 1);
            long above = VoxyLodProvider.position(3, 0, 2, 0);
            long near = VoxyLodProvider.position(0, 0, -1, 0);
            require(!VoxyLodProvider.baseRange(strict8, null, index, side, margin)
                            && VoxyLodProvider.baseRange(strict8, null, index, side, ExternalLodProvider.View.KEEP_BLOCKS)
                            && VoxyLodProvider.baseRange(voxyView(192, radius, 8), null, index, side, margin),
                    "Strict admission and retention respond to movement with their respective margins");
            require(VoxyLodProvider.movedFromScan(strict8, 96, -96)
                            && !VoxyLodProvider.movedFromScan(strict8, 64, -64)
                            && !VoxyLodProvider.movedFromScan(strict16, 96, -96)
                            && !VoxyLodProvider.movedFromScan(game, 96, -96),
                    "Strict circular coverage rescans after diagonal drift crosses the read margin");
            require(!VoxyLodProvider.baseRange(strict8, null, index, corner, margin)
                            && !VoxyLodProvider.baseRange(strict8, null, index, above, margin)
                            && VoxyLodProvider.baseRange(strict8, null, index, near, margin),
                    "Strict admission preserves the circle, dimension height and native near detail");
        }
    }

    private static ExternalLodProvider.View voxyView(int x, int radius, int strictMaxVoxel) {
        return new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                x, 0, 4, radius, FarTerrainSettings.Source.AUTO, 1, strictMaxVoxel);
    }

    private static void checkVoxyStrictScheduling() {
        var view = voxyView(0, 64, 4);
        var index = new VoxyLodIndex();
        var regular = new LongLinkedOpenHashSet();
        var sent = new LongOpenHashSet();
        // This page intersects the movement halo outside the strict circle.
        long halo = VoxyLodProvider.position(2, 8, 0, 4);
        long outerDisk = VoxyLodProvider.position(2, -8, 0, 0);
        long nearDisk = VoxyLodProvider.position(2, 0, 0, 0);
        index.add(halo, true);
        index.add(outerDisk, true);
        regular.add(halo);
        for (int i = 0; i < 255; i++) regular.add(VoxyLodProvider.position(3, i, 0, 1));
        var strict = new VoxyStrictPages(view, 1, regular::remove);
        require(VoxyLodProvider.baseRange(view, null, index, halo, ExternalLodProvider.View.MOVE_BLOCKS)
                        && !strict.requires(index, halo),
                "The retained halo must remain eligible without claiming a strict circle slot");

        require(strict.discover(index, sent, 1) == 1 && strict.pending.isEmpty(),
                "A bounded index walk must resume at its previous node");
        strict.discover(index, sent, 8);
        require(strict.pending.size() == 1 && strict.pending.firstLong() == outerDisk && regular.size() == 256,
                "A full regular FIFO and circle-exterior work cannot delay native strict discovery");

        // The older walk has a tail and its FIFO is full. The new target tier must start immediately.
        var newlyIndexed = new VoxyLodIndex();
        newlyIndexed.add(nearDisk, true);
        index.merge(newlyIndexed);
        regular.removeLastLong();
        regular.add(nearDisk);
        strict.indexMerged(2);
        require(strict.pending.isEmpty() && strict.discover(index, sent, 12) > 0
                        && strict.pending.size() == 1 && strict.pending.firstLong() == nearDisk
                        && !regular.contains(nearDisk) && regular.contains(halo),
                "Accepting the requested tier must preempt an old walk and deduplicate the promoted native page");
        require(!strict.prefersRequired(false) && strict.prefersRequired(true),
                "Let the regular startup preview run before giving the strict circle priority");
        for (int i = 0; i < 4; i++) {
            require(strict.prefersRequired(true), "Strict coverage must advance while regular pages keep arriving");
            strict.choseRequired();
        }
        require(!strict.prefersRequired(true), "Give a regular page an opportunity after four qualifying reads");
        strict.choseRegular();
        require(strict.prefersRequired(true), "A regular read restores the strict share");

        strict.move(128, 0);
        require(!strict.requires(index, halo), "Moving partway to a retained page must preserve the circle edge");
        strict.move(192, 0);
        strict.restart();
        require(strict.pending.isEmpty() && strict.requires(index, halo) && !strict.requires(index, outerDisk),
                "After recentering, rescan the new circle and reconsider previously retained halo pages");

        long nativeChild = VoxyLodProvider.position(1, 2, 0, 0);
        sent.add(nearDisk);
        sent.add(halo);
        strict.discover(index, sent, 32);
        require(strict.pending.isEmpty(), "A missing tier must stay uncovered until a real native key is seen");
        index.add(nativeChild, false);
        strict.requestDiscovery();
        strict.discover(index, sent, 32);
        require(strict.pending.size() == 1 && strict.pending.firstLong() == nativeChild,
                "A newly observed native descendant must wake discovery in a missing strict branch");
    }

    private static void checkVoxyVisibleScheduling() {
        var view = voxyView(0, 48, 0);
        var index = new VoxyLodIndex();
        var sent = new LongOpenHashSet();
        var visible = new VoxyVisiblePages(view, 1);
        var projection = new VoxyLodProjection(camera(0, 160, 0, 0, 70, 1600, 900), 64);
        long near = VoxyLodProvider.position(0, 2, 5, 0);
        long far = VoxyLodProvider.position(0, 5, 5, 0);
        long below = VoxyLodProvider.position(0, 4, 2, 0);
        long behind = VoxyLodProvider.position(0, -4, 5, 0);
        long outside = VoxyLodProvider.position(0, 7, 5, 0);
        long published = VoxyLodProvider.position(0, 1, 5, 0);
        sent.add(published);
        for (long key : new long[]{far, below, behind, outside, near, published}) index.add(key, true);
        visible.restart(projection);
        require(visible.discover(index, sent, 1) == 1 && visible.pending.isEmpty(),
                "A visible search must obey a single-node work budget");
        visible.discover(index, sent, 64);
        require(visible.pending.size() == 1 && visible.pending.firstLong() == near && visible.discover(index, sent, 64) == 0,
                "Nearest visible unsent leaf must cross missing parent levels and respect the queue bound");
        require(!visible.prefersVisible(false), "Keep the initial preview eligible before promoting leaves");
        for (int i = 0; i < 3; ++i) {
            require(visible.prefersVisible(true), "Promote the visible cut while the background FIFO is full");
            visible.choseVisible();
        }
        require(!visible.prefersVisible(true), "Reserve a turn for background pages during sustained refinement");
        visible.choseRegular();
        require(visible.prefersVisible(true), "Background progress restores near priority");
        for (long expected : new long[]{near, below, far}) {
            require(visible.pending.size() == 1 && visible.pending.removeFirstLong() == expected,
                    "Visible priority must include height and resume rather than restart at the closest root");
            sent.add(expected);
            visible.discover(index, sent, 64);
        }
        require(visible.pending.isEmpty(), "Back-facing pages and the movement halo belong to the ordinary walk");
        long inserted = VoxyLodProvider.position(0, 3, 5, 0);
        index.add(inserted, false);
        visible.requestDiscovery();
        visible.discover(index, sent, 64);
        require(visible.pending.contains(inserted), "A live import must wake a finished walk");
        visible.restart(new VoxyLodProjection(yaw(projection.camera(), 180, 0), 64));
        visible.discover(index, sent, 64);
        require(visible.pending.size() == 1 && visible.pending.firstLong() == behind,
                "A camera turn must preempt stale visible work without forgetting published pages");
    }

    private static void checkVoxyCoverageScheduling() {
        var view = voxyView(0, 48, 0);
        var index = new VoxyLodIndex();
        var sent = new LongOpenHashSet();
        long near = VoxyLodProvider.position(4, 0, 0, 0);
        long far = VoxyLodProvider.position(4, 1, 0, 0);
        long child = VoxyLodIndex.child(near, 0);
        long orphan = VoxyLodProvider.position(3, -2, 0, 0);
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z) index.add(VoxyLodProvider.position(0, x, 0, z), true);
        for (long key : new long[]{far, child, orphan, near}) index.add(key, true);
        var coverage = new VoxyCoveragePages(1);
        require(coverage.discover(view, null, index, sent, 1) == 1, "Honor the coarse discovery budget");
        coverage.discover(view, null, index, sent, 32);
        require(coverage.pending.firstLong() == near && coverage.prefersCoverage(),
                "The nearest stored root starts coverage even when a branch has many leaves");
        coverage.choseCoverage();
        require(!coverage.prefersCoverage(), "Let visible and background refinement progress between previews");
        coverage.choseRefinement();
        require(coverage.prefersCoverage(), "A refinement must restore coarse priority");
        for (int i = 0; i < 4; ++i) {
            require(coverage.pending.size() == 1, "Bound and resume breadth-first previews");
            long key = coverage.pending.removeFirstLong();
            require((i == 0 && key == near) || (i == 1 && key == far) || (i >= 2 && (key == child || key == orphan)),
                    "Every stored root precedes tier 3, including children with no parent record");
            require(sent.add(key), "No duplicate preview");
            coverage.discover(view, null, index, sent, 32);
        }
        coverage.restart();
        coverage.discover(view, null, index, sent, 64);
        require(coverage.pending.isEmpty(), "A rescan must skip retained records");
    }

    private static void checkVoxyBasePriority() {
        var view = voxyView(0, 48, 0);
        var index = new VoxyLodIndex();
        var sent = new LongOpenHashSet();
        long first = VoxyLodProvider.position(0, -1, 5, 0);
        long last = VoxyLodProvider.position(0, 6, 5, 0);
        long projected = VoxyLodProvider.position(0, 13, 5, 0);
        long margin = VoxyLodProvider.position(0, 8, 5, 0);
        long behind = VoxyLodProvider.position(0, -9, 5, 0);
        long outer = VoxyLodProvider.position(3, 3, 0, 1);
        for (long key : new long[]{behind, first, last, projected, margin, outer}) index.add(key, true);
        var projection = new VoxyLodProjection(camera(0, 160, 0, 0, 70, 1920, 1080), 1);
        var coverage = new VoxyCoveragePages(8);
        coverage.discover(view, projection, index, sent, 128);
        require(coverage.pending.isEmpty(), "An outer-band preview cannot overtake the requested tiers");
        var base = new VoxyBasePages(1, 1);
        for (int i = 0; i < 256 && !base.prefetchReady(); i++) {
            base.discover(view, projection, index, sent, null, 1, true);
            if (!base.initial.isEmpty()) {
                long key = base.initial.removeFirstLong();
                require((key == first || key == last) && sent.add(key), "A margin page displaced a nominal leaf");
            }
            if (!base.extra.isEmpty()) {
                long key = base.extra.removeFirstLong();
                require(key == projected && sent.add(key), "Keep the independent projected page quota");
            }
        }
        require(sent.size() == 3 && base.prefetchReady(), "Nominal and projected work must complete before prefetch");
        for (int i = 0; i < 256 && base.prefetch.isEmpty(); i++)
            base.discover(view, projection, index, sent, null, 1, true);
        require(base.prefetch.size() == 1, "The margin still advances with a one-page queue");
        long added = VoxyLodProvider.position(0, 2, 5, 0);
        index.add(added, true);
        base.requestDiscovery();
        require(!base.prefetchReady(), "A new request immediately preempts the movement pass");
        base.discover(view, projection, index, sent, null, 128, false);
        require(base.initial.size() == 1 && base.initial.firstLong() == added,
                "The full margin queue cannot stall a later requested branch");
        sent.add(base.initial.removeFirstLong());
        for (int i = 0; i < 256 && sent.size() < 7; i++) {
            base.discover(view, projection, index, sent, null, 2, false);
            if (base.prefetchReady() && !base.prefetch.isEmpty())
                require(sent.add(base.prefetch.removeFirstLong()), "Duplicate margin read");
        }
        require(sent.contains(margin) && sent.contains(behind) && sent.contains(outer),
                "Retain both sides of the movement band even when projected capacity runs out");
    }

    private static void checkVoxyDirtyAdmission() {
        var updates = new VoxyLodProvider.DirtyPages();
        for (int i = 0; i < 8192; i++) updates.offer(i, false, false);
        updates.offer(9000, false, true);
        updates.offer(9001, true, false);
        updates.offer(9002, true, false);
        updates.offer(9001, true, false);
        require(updates.size() == 8195 && updates.sentCount() == 2
                        && updates.admitted(true, false).firstLong() == 9001,
                "A full import must not hide or reorder already published updates");
        require(updates.remove(9001) && updates.admitted(true, false).firstLong() == 9002,
                "The next refresh remains available without rotating new pages");
        require(!updates.beginRead(9002, true) && updates.admitted(true, false).firstLong() == 9002,
                "A queued eviction must preserve a resident refresh until the remove is published");
        require(updates.beginRead(9002, false) && updates.admitted(true, false).isEmpty() && updates.size() == 8193,
                "A cancelled eviction must refresh the retained page without waiting for regular capacity");
        for (int i = 0; i < 8192; i++) {
            require(updates.admitted(false, true).firstLong() == i && updates.remove(i),
                    "Resume every unsent key in order");
        }
        require(updates.admitted(false, false).isEmpty()
                        && updates.admitted(false, true).firstLong() == 9000,
                "New dirty margin pages also wait for requested work");
        updates.offer(9000, false, false);
        require(updates.size() == 1 && updates.admitted(false, false).firstLong() == 9000,
                "Promote a movement-band update exactly once when it enters the requested area");
        updates.remove(9000);
        long evicting = VoxyLodProvider.position(0, -200, 0, 0);
        updates.offer(evicting, true, false);
        updates.offer(VoxyLodProvider.position(0, -199, 0, 0), false, true);
        updates.offer(VoxyLodProvider.position(0, -198, 0, 0), false, false);
        updates.offer(VoxyLodProvider.position(0, 1, 0, 0), false, true);
        updates.trim(new VoxyLodIndex.Scope(0, 0, 2048, -64, 320));
        require(updates.size() == 2 && !updates.beginRead(evicting, true)
                        && updates.remove(evicting) && updates.sentCount() == 0 && updates.size() == 1,
                "Trim old unsent work only, keeping an out-of-scope published refresh through its eviction");
    }

    private static void checkVoxyFlight() {
        var view = voxyView(0, 48, 0);
        var index = new VoxyLodIndex();
        var sent = new LongOpenHashSet();
        var near = new VoxyVisiblePages(view, 1);
        var mid = new VoxyVisiblePages(view, 2, 1);
        var base = new VoxyBasePages(16, 4);
        long leaf = VoxyLodProvider.position(0, 4, 5, 0);
        long tree = VoxyLodProvider.position(1, 4, 2, 0);
        long behind = VoxyLodProvider.position(0, -4, 5, 0);
        long ahead = VoxyLodProvider.position(0, 8, 5, 0);
        for (long key : new long[]{leaf, tree, behind, ahead}) index.add(key, true);
        var first = new VoxyLodProjection(camera(0, 160, 0, 0, 70, 1600, 900), 1);
        near.move(first);
        mid.move(first);
        // With one node per camera update, restarting the walk at every
        // accepted projection never reaches a single leaf.
        int visited = 0;
        for (int i = 0; i < 12 && near.pending.isEmpty(); i++) {
            var next = new VoxyLodProjection(camera(4 * i, 160, 0, 0, 70, 1600, 900), 1);
            require(!near.move(next), "Small movement threw away an unfinished visible search");
            visited += near.discover(index, sent, 1, base);
        }
        require(visited <= 12 && near.pending.contains(leaf), "Native leaf starved on a moving camera");
        mid.discover(index, sent, 64);
        require(mid.pending.size() == 1 && mid.pending.contains(tree), "A full leaf queue blocked visible d1");
        near.pending.clear();
        sent.add(leaf);
        sent.add(tree);
        sent.add(behind);
        near.discover(index, sent, 64, base);
        require(base.prefetch.contains(ahead) && near.pending.isEmpty() && !base.prefetchReady(),
                "The forward band must use existing optional capacity and respect ordinary priority");
        for (int i = 0; i < 64 && !base.prefetchReady(); i++) {
            base.viewChanged();
            base.discover(view, first, index, sent, null, 1, true);
        }
        require(base.prefetchReady(), "Coalesced camera changes must leave a front prefetch opportunity");
        sent.remove(behind);
        var reverse = new VoxyLodProjection(yaw(first.camera(), 180, 0), 1);
        require(near.move(reverse), "A reversal must rebase visible priority");
        base.changedFront();
        near.discover(index, sent, 64, base);
        require(near.pending.contains(behind) && !base.prefetch.contains(ahead), "Turn retained the old front");
        require(near.move(new VoxyLodProjection(yaw(first.camera(), 180, 1), 1)) && near.pending.isEmpty(),
                "Teleport retained work from the old eye");
        for (int i = 0; i < 3; i++) {
            require(near.prefersVisible(true, true), "d1 needs to borrow empty d0 read opportunities");
            near.choseVisible();
        }
        require(!near.prefersVisible(true, true), "The two visible queues must share one background fairness bound");
        var priority = new VoxyVisiblePages(view, 1);
        var branches = new VoxyLodIndex();
        long underEye = VoxyLodProvider.position(0, 0, 5, 0);
        long transition = VoxyLodProvider.position(0, 2, 5, 0);
        for (long key : new long[]{underEye, transition, leaf}) branches.add(key, true);
        var published = new LongOpenHashSet();
        priority.move(first);
        priority.discover(branches, published, 64);
        require(priority.pending.removeFirstLong() == transition, "The near boundary must have an early opportunity");
        priority = new VoxyVisiblePages(view, 1);
        priority.move(first);
        priority.move(new VoxyLodProjection(camera(4, 160, 0, 0, 70, 1600, 900), 1));
        priority.discover(branches, published, 64);
        require(priority.pending.removeFirstLong() == leaf, "Forward motion should lead only within the same tier");
        published.add(leaf);
        published.add(transition);
        priority.discover(branches, published, 64);
        require(priority.pending.contains(underEye), "Focus ordering must not assume actual near-mask coverage");
        System.out.println("Voxy moving single-node walk reached native d0 after " + visited + " nodes. Independent d1 and reversal passed.");
    }

    private static void checkVoxyResidency() {
        long r = ExternalLodRing.VOXY_PAGE_RESERVE;
        var needed = new LongOpenHashSet();
        var cache = new VoxyResidency(needed::contains);
        cache.admission(ExternalLodRing.VoxyFlow.LEGACY, 0, 0);
        require(cache.prefetch && cache.free == -1, "Older viewers do not report zero raw headroom");
        cache.admission(ExternalLodRing.VoxyFlow.DRAINING, 16 * r, 0);
        require(!cache.prefetch && cache.keepMargin() == 256, "In-flight debit caused a residency purge");
        cache.admission(ExternalLodRing.VoxyFlow.READY, 12 * r, 10 * r - 1);
        require(!cache.prefetch, "Optional work spent the flight reserve");
        cache.admission(ExternalLodRing.VoxyFlow.READY, 12 * r, 10 * r);
        require(cache.prefetch, "Optional work never resumed after credit returned");
        for (int i = 0; i < 8192; i++) cache.sent.add(i);
        cache.admission(ExternalLodRing.VoxyFlow.RAW_LIMIT, 0, 0);
        require(!cache.prefetch && cache.keepMargin() == 64, "Actual pressure did not release stale pages");
        for (int i = 0; i < 64; i++) {
            cache.move(i * 32, 0);
            cache.scan(128, i);
            require(cache.removals.size() == (i + 1) * 128, "Repeated motion skipped or overran the bounded scan");
        }
        long back = cache.removals.removeFirstLong();
        needed.add(back);
        require(!cache.valid(back) && cache.cancelled == 1 && cache.sent.contains(back),
                "Reversal must cancel an unpublished removal");
        cache.admission(ExternalLodRing.VoxyFlow.READY, 7 * r, 2 * r);
        require(cache.keepMargin() == 64, "No hysteresis in the return band");
        cache.admission(ExternalLodRing.VoxyFlow.READY, 8 * r, 2 * r);
        require(cache.keepMargin() == 256 && !cache.prefetch, "Return band did not recover independently of prefetch");
        for (int radius : new int[]{48, 128}) {
            var index = new VoxyLodIndex();
            var trail = new LongOpenHashSet();
            int peak = 0;
            for (int i = -128; i <= 128; i++) {
                int x = 32 * i;
                var view = voxyView(x, radius, 0);
                var eye = new VoxyLodProjection(camera(x, 160, 0, 0, 70, 1600, 900), 64);
                long forward = VoxyLodProvider.position(0, i + 18, 5, 0);
                long rear = VoxyLodProvider.position(0, i - 18, 5, 0);
                require(VoxyLodProvider.retain(view, eye, index, forward, false, 64)
                                && VoxyLodProvider.retain(view, eye, index, rear, true, 64)
                                && !VoxyLodProvider.retain(view, eye, index, rear, false, 64),
                        "Protect visible or projected native detail without retaining a far-radius ordinary trail");
                trail.add(VoxyLodProvider.position(0, i, 5, 0));
                for (var it = trail.iterator(); it.hasNext();) {
                    if (!VoxyLodProvider.retain(view, eye, index, it.nextLong(), false, 64)) it.remove();
                }
                peak = Math.max(peak, trail.size());
            }
            require(peak <= 10, "Ordinary leaf retention scaled with configured far radius");
            System.out.println("Voxy " + radius + " chunks, 8192-block forward flight, retained native trail peak " + peak);
        }
    }

    private static void checkVoxySoftChanges() {
        var view = voxyView(0, 48, 0);
        var index = new VoxyLodIndex();
        long edge = VoxyLodProvider.position(0, 10, 5, 12);
        var eye = camera(0, 160, 0, 0, 70, 1600, 900);
        var front = new VoxyLodProjection(eye, 64);
        var turn = new VoxyLodProjection(yaw(eye, -10, 0), 64);
        var zoom = new VoxyLodProjection(camera(0, 160, 0, 0, 63, 1600, 900), 64);
        var visible = new VoxyVisiblePages(view, 1);
        visible.move(front);
        var live = new VoxyLodProjection[]{front};
        var cache = new VoxyResidency(key -> VoxyLodProvider.retain(view, live[0], index, key, false, 64));
        cache.sent.add(edge);
        long free = 2 * ExternalLodRing.VOXY_PAGE_RESERVE - 1;
        cache.admission(ExternalLodRing.VoxyFlow.DIRTY_ONLY, free, free);
        cache.scan(128, 1);
        require(cache.removals.isEmpty(), "Visible fine child lacks a parent acknowledgement");
        require(!visible.move(turn), "A ten degree yaw should not reset visible discovery");
        live[0] = turn;
        cache.viewChanged();
        cache.scan(128, 2);
        require(cache.removals.remove(edge), "Soft yaw left a releasable child stranded");
        live[0] = front;
        require(!cache.valid(edge), "A cancelled soft removal must not discard a resident refresh");
        for (int i = 0; i < 180; i += 5) {
            live[0] = new VoxyLodProjection(yaw(eye, i, 0), 64);
            cache.viewChanged();
            cache.scan(128, 3 + i * 1_000_000L);
        }
        require(cache.checked == 2, "Frequent soft changes started redundant scans");
        cache.scan(128, 201_000_000L);
        require(cache.removals.remove(edge), "The final turn was never serviced once movement stopped");
        visible.move(front);
        require(!visible.move(zoom), "Minor FOV change should not reset the walk");
        live[0] = zoom;
        cache.viewChanged();
        cache.scan(128, 402_000_000L);
        require(cache.removals.contains(edge), "A zoom that changes retention needs an independent rescan");
        cache.scan(128, 900_000_000L);
        require(cache.checked == 4, "A stable view must stop scanning");
        var updates = new VoxyLodProvider.DirtyPages();
        for (int i = 0; i < 8192; i++) updates.offer(i, false, false);
        require(updates.deferNew(edge) && !updates.deferNew(1), "Bound unseen dirty updates independently of residents");
        index.add(edge, false);
        index.deferDirty(edge);
        var disk = new VoxyLodIndex();
        disk.add(edge, true);
        index.merge(disk);
        require(index.takeDirty(edge) && !index.takeDirty(edge), "Cold index merge lost or repeated a deferred change");
        index.deferDirty(edge);
        index.forget(edge);
        require(!index.takeDirty(edge), "A deleted section inherited a deferred change");
    }

    private static void checkVoxySpillPromotion() {
        var view = voxyView(0, 48, 0);
        var index = new VoxyLodIndex();
        var base = new VoxyBasePages(2, 2);
        var sent = new LongOpenHashSet();
        long first = VoxyLodProvider.position(0, 1, 0, 0);
        long tail = VoxyLodProvider.position(0, 2, 0, 0);
        long spill = VoxyLodProvider.position(0, 3, 0, 0);
        for (long key : new long[]{first, tail, spill}) index.add(key, false);
        index.deferDirty(tail);
        base.discover(view, null, index, sent, null, 256, true);
        require(base.initial.size() == 2 && base.initial.lastLong() == tail, "Expected a full ordinary queue");
        base.prefetch.add(spill);
        base.extra.add(spill);
        base.promoteDeferred(spill);
        base.promoteDeferred(spill);
        require(base.prefetch.isEmpty() && base.extra.isEmpty() && base.initial.size() == 2
                && base.initial.removeFirstLong() == spill && base.initial.removeFirstLong() == first,
                "Spill priority must keep the cap, deduplicate and preserve older work");
        sent.add(first);
        sent.add(spill);
        for (int i = 0; i < 3 && !base.initial.contains(tail); ++i)
            base.discover(view, null, index, sent, null, 256, true);
        require(base.initial.contains(tail) && index.takeDirty(tail) && !index.takeDirty(tail),
                "The displaced tail needs rediscovery and exactly one dirty read");
    }

    private static void checkDhReadOrder() {
        require(DhLodProvider.detailForDistance(96, 0, 12, 2.0) == 0
                && DhLodProvider.detailForDistance(383, 0, 12, 2.0) == 0
                && DhLodProvider.detailForDistance(384, 0, 12, 2.0) == 1
                && DhLodProvider.detailForDistance(767, 0, 12, 2.0) == 1
                && DhLodProvider.detailForDistance(768, 0, 12, 2.0) == 2,
                "DH BLOCK + MEDIUM detail boundaries");
        require(DhLodProvider.detailForDistance(96, 2, 12, 2.0) == 2
                && DhLodProvider.detailForDistance(563, 0, 16, 2.2) == 0
                && DhLodProvider.detailForDistance(564, 0, 16, 2.2) == 1,
                "DH quality settings did not affect the near detail");
        for (int seam = 0; seam <= 8; seam++) {
            int[] levels = new int[9];
            DhLodProvider.fillScanOrder(levels, seam, -1);
            require(levels[0] == seam && (seam == 8 || levels[1] == seam + 1), "DH did not index the near details first");
            require(Arrays.stream(levels).distinct().count() == 9 && Arrays.stream(levels).min().orElseThrow() == 0
                    && Arrays.stream(levels).max().orElseThrow() == 8, "DH scan dropped a native level");
        }

        int[] levels = new int[9];
        DhLodProvider.fillScanOrder(levels, 0, -1);
        checkDhCoverageOrder();
        checkDhRefinement();
        var queue = new DhLodProvider.ReadQueue(-1);
        long seam = DhLodProvider.position(0, -2, -1);
        long neighbor = DhLodProvider.position(1, -2, -1);
        long large = DhLodProvider.position(8, -1, -1);
        long medium = DhLodProvider.position(7, -1, -1);
        queue.add(large, false);
        queue.add(seam, false);
        queue.add(seam, true);
        queue.add(medium, false);
        queue.add(neighbor, false);
        require(queue.poll(levels, true) == seam, "DH ready coarse work displaced the first seam request");
        require(queue.poll(levels, false) == neighbor && queue.poll(levels, false) == large
                && queue.poll(levels, false) == medium && queue.isEmpty(), "DH level rotation or deduplication failed");
        require(DhLodProvider.chooseReadyRead(1, 0, 0, false) == 1
                && DhLodProvider.chooseReadyRead(1, 0, 3, false) == 0,
                "DH ready reads lost seam preference or forward progress of other levels");
        require(DhLodProvider.chooseReadyRead(-1, 0, 0, true) < 0
                && DhLodProvider.chooseReadyRead(-1, 0, 0, false) == 0,
                "DH must release other levels when a known first seam DB read has no remaining priority time");

        var view = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                0, 0, 6, 512, FarTerrainSettings.Source.DH, 1, 0);
        var quality = new DhLodProvider.HorizontalQuality(0, 12, 2.0);
        require(quality.readReach(view, 0) == 383 && quality.readReach(view, 1) == 767
                && quality.readReach(view, 4) == 6143 && quality.readReach(view, 5) == 8192
                && quality.readReach(view, 8) == 8192, "DH BLOCK + MEDIUM read bands and full-distance fallback");
        var smaller = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                0, 0, 6, 256, FarTerrainSettings.Source.DH, 1, 0);
        require(quality.readReach(smaller, 4) == 4096 && quality.readReach(smaller, 5) == 4096,
                "DH read bands must respect the bridge radius");
        var coarse = new DhLodProvider.HorizontalQuality(2, 20, 2.2);
        require(coarse.readReach(view, 0) == view.reach(0, 8) && coarse.readReach(view, 2) == 3407,
                "DH read bands lost its supported finer tiers or ignored a high-quality profile");
        int[] pages = new int[64];
        DhLodProvider.orderPages(pages, view, seam, 0, true);
        int first = pages[0];
        require(DhLodProvider.seamScore(0, 0, 96, -128 + (first % 8) * 8, -64 + (first / 8) * 8, 8) == 0
                && DhLodProvider.seamScore(0, 0, 96, -128, -64, 8) > 0,
                "DH seam lease emitted its unrelated row-major corner first");
        require(Arrays.stream(pages).distinct().count() == 64, "DH priority lost or duplicated pages");
        DhLodProvider.orderPages(pages, view, DhLodProvider.position(8, 0, 0), 0, false);
        require(pages[0] == 1 && pages[63] == 0 && Arrays.stream(pages).distinct().count() == 64,
                "DH coarse cold fallback must send far pages before its seam page and preserve all native pages");
        DhLodProvider.orderPages(pages, view, neighbor, 0, false);
        require(pages[0] == 0 && pages[63] == 63, "DH adjacent detail lost its row-major order");
    }

    private static void checkDhRefinement() {
        var game = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                -248, 8, 12, 128, FarTerrainSettings.Source.DH, 1, 0);
        long[] palette = {Long.MIN_VALUE, 42L};
        var cap = LongArrayList.of(dhValue(0, 218, 167, 0), dhValue(1, 216, 2, 0),
                dhValue(1, 210, 6, 0), dhValue(0, 170, 40, 0), dhValue(1, 168, 2, 0));
        require(DhLodProvider.detachedTop(cap, palette), "A tall gap under a thin cap should request a native child");
        cap.set(3, dhValue(0, 202, 8, 0));
        require(!DhLodProvider.detachedTop(cap, palette), "Small canopy gaps must not consume the refinement budget");
        cap.set(2, dhValue(1, 170, 46, 0));
        cap.set(3, dhValue(0, 130, 40, 0));
        require(!DhLodProvider.detachedTop(cap, palette), "A deep cave must not promote the entire hillside");
        require(!DhLodProvider.detachedTop(LongArrayList.of(dhValue(0, 0, 385, 0)), palette),
                "Known air is not an island");

        var overview = new DhLodProvider.Overview();
        long section = DhLodProvider.position(6, -1, -1);
        long parent = DhLodProvider.position(7, -1, -1);
        long root = DhLodProvider.position(8, -1, -1);
        require(overview.needed(game, parent, 63), "No d6 receipt means the parent is still required");
        for (int i : new int[] {54, 55, 62}) overview.record(section, i, true);
        require(overview.needed(game, parent, 63), "One missing d6 child must retain the parent");
        overview.record(section, 63, true);
        require(!overview.needed(game, parent, 63) && overview.needed(game, root, 63),
                "Bit 63 and negative coordinates must resolve exactly four covered children");
        for (int z = 4; z < 8; z++) for (int x = 4; x < 8; x++) overview.record(section, z * 8 + x, true);
        require(!overview.needed(game, root, 63), "All sixteen d6 children should supersede their root");
        require(overview.record(section, 63, false) && overview.needed(game, parent, 63)
                && overview.needed(game, root, 63), "Partial data or removal must reenable both fallback levels");
        require(!overview.record(section, 63, false), "A repeated removal must not cause another rescan");
        require(overview.needed(game, DhLodProvider.position(2, 0, 0), 63), "Never suppress an actual refinement");
    }

    private static void checkDhCoverageOrder() {
        var game = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                -248, 8, 12, 128, FarTerrainSettings.Source.DH, 1, 0);
        var strict = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                -248, 8, 12, 128, FarTerrainSettings.Source.DH, 1, 16);
        require(DhLodProvider.seedCoverage(game) && !DhLodProvider.seedCoverage(strict),
                "Game preview must not change strict LOD selection");
        for (int seam = 0; seam <= 8; seam++) {
            int[] order = new int[9];
            DhLodProvider.fillScanOrder(order, seam, -1);
            DhLodProvider.prioritizeCoverage(order);
            require(order[0] == 6 && order[1] == 3 && Arrays.stream(order).distinct().count() == 9,
                    "DH overview must precede refinement without losing a detail");
        }
        long key = DhLodProvider.position(6, 0, -1);
        long mask = 0;
        for (int i = 0; i < 64; i++) {
            if (DhLodProvider.overviewPage(game, key, i)) mask |= 1L << i;
        }
        require(mask != 0 && mask != -1L && DhLodProvider.needsCoverage(game, key, 0)
                && !DhLodProvider.needsCoverage(game, key, mask), "Cold preview must have a bounded footprint");
        var priority = new it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet();
        long seam = DhLodProvider.position(3, -1, 0);
        priority.add(seam);
        DhLodProvider.promoteOverview(strict, key, 0, priority);
        DhLodProvider.promoteOverview(game, key, mask, priority);
        require(priority.size() == 1, "An ordinary refresh or strict request must retain its normal priority");
        long interrupted = DhLodProvider.position(6, -1, -1);
        DhLodProvider.promoteOverview(game, interrupted, Long.MIN_VALUE, priority);
        DhLodProvider.promoteOverview(game, interrupted, Long.MIN_VALUE, priority);
        require(priority.size() == 2 && priority.removeFirstLong() == interrupted && priority.firstLong() == seam,
                "A dirty or interrupted overview read must regain priority exactly once");
        var moved = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                264, 8, 12, 128, FarTerrainSettings.Source.DH, 1, 0);
        require(DhLodProvider.needsCoverage(moved, key, mask), "A recenter must request the previously skipped edge");
        for (int dx : new int[]{-384, -128, 0, 127, 384}) for (int dz : new int[]{-384, -128, 0, 127, 384}) {
            int cx = (game.x() + dx) & ~15, cz = (game.z() + dz) & ~15;
            for (int x = (cx - 2048) >> 9; x <= (cx + 2048) >> 9; x++) {
                for (int z = (cz - 2048) >> 9; z <= (cz + 2048) >> 9; z++) {
                    long section = DhLodProvider.position(6, x >> 3, z >> 3);
                    require(DhLodProvider.overviewPage(game, section, (x & 7) + 8 * (z & 7)),
                            "Preview lost a page between scans or across the negative world axis");
                }
            }
        }
    }

    private static void checkDhStrictReadOrder() {
        var quality = new DhLodProvider.HorizontalQuality(0, 12, 2.0);
        var game = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                128, 0, 4, 512, FarTerrainSettings.Source.AUTO, 1, 0);
        for (int cap = 2; cap <= 4; cap++) {
            var strict = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                    128, 0, 4, 512, FarTerrainSettings.Source.AUTO, 1, 1 << cap);
            require(!strict.sameConfiguration(game, ExternalLodEncoder.DH)
                            && strict.sameConfiguration(game, ExternalLodEncoder.BUILTIN),
                    "A strict quality change replaces the DH epoch and leaves the built-in source identity intact");
            for (int detail = 0; detail <= 8; detail++) {
                int expected = detail == cap ? 8192 : quality.readReach(game, detail);
                require(quality.readReach(strict, detail) == expected, "Strict DH must extend only the max-voxel detail");
            }
            for (int seam = 0; seam <= cap; seam++) {
                int[] order = new int[9];
                DhLodProvider.fillScanOrder(order, seam, cap);
                require(order[0] == seam && (seam == cap || order[1] == cap)
                        && Arrays.stream(order, 0, cap + 1).max().orElseThrow() == cap
                        && Arrays.stream(order).distinct().count() == 9,
                        "Strict DH must index the seam and full-radius detail before any fallback, then visit all levels");
            }
            int stride = 64 << cap;
            int[] sampleCoordinates = {8192, 0, -8192, 0, 0, 8192, 0, -8192, 5792, 5792, -5792, -5792};
            for (int i = 0; i < sampleCoordinates.length; i += 2) {
                int px = 128 + sampleCoordinates[i];
                int pz = sampleCoordinates[i + 1];
                require(DhLodProvider.inStrictRange(strict, 128, 0, Math.floorDiv(px, stride) * stride,
                        Math.floorDiv(pz, stride) * stride, cap, 8192, ExternalLodProvider.View.MOVE_BLOCKS),
                        "A native section on the strict circle boundary must remain eligible");
            }
            require(!DhLodProvider.inStrictRange(strict, 128, 0, 8192, 8192, cap, 8192,
                    ExternalLodProvider.View.KEEP_BLOCKS), "Strict DH must discard sections beyond the padded circle corners");
        }

        var strict = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                624, 0, 4, 512, FarTerrainSettings.Source.DH, 1, 16);
        require(!DhLodProvider.inStrictRange(strict, 624, 0, 9216, 0, 4, 8192, ExternalLodProvider.View.MOVE_BLOCKS)
                && DhLodProvider.inStrictRange(strict, 624, 0, 9216, 0, 4, 8192, ExternalLodProvider.View.KEEP_BLOCKS),
                "The DH removal window must retain a section beyond the read window until it leaves the outer margin");

        int[] order = new int[9];
        DhLodProvider.fillScanOrder(order, 0, 4);
        var queue = new DhLodProvider.ReadQueue(4);
        long preview = DhLodProvider.position(5, -1, 0);
        queue.add(preview, false);
        require(queue.poll(order, true) == preview, "A cold DH preview must progress while qualifying work is absent");
        queue.add(preview, false);
        long seam = DhLodProvider.position(0, 0, 0);
        queue.add(seam, true);
        for (int x = -4; x <= 4; x++) queue.add(DhLodProvider.position(4, x, 0), false);
        require(queue.poll(order, true) == seam, "The conforming seam must be first");
        for (int i = 0; i < 7; i++) {
            require(DhLodProvider.detail(queue.poll(order, false)) == 4, "Coarse preview displaced conforming strict reads");
        }
        require(queue.poll(order, false) == preview && DhLodProvider.detail(queue.poll(order, false)) == 4,
                "Strict DH must budget preview progress without exhausting qualified reads first");

        DhLodProvider.fillScanOrder(order, 0, 0);
        var finest = new DhLodProvider.ReadQueue(0);
        long regularFinest = DhLodProvider.position(0, 2, 0);
        long firstPreview = DhLodProvider.position(1, 0, 0);
        finest.add(firstPreview, false);
        finest.add(regularFinest, false);
        require(finest.poll(order, false) == regularFinest && finest.poll(order, false) == firstPreview,
                "Single-detail strict queues must not start their regular rotation in the coarse preview range");
    }

    private static void checkDhCompletedReadOrder() {
        long far = DhLodProvider.position(4, -6, -5);
        long near = DhLodProvider.position(1, 0, 0);
        long seam = DhLodProvider.position(0, 0, 0);
        var pending = new CompletableFuture<Object>();
        var done = CompletableFuture.completedFuture(new Object());
        LongPredicate isSeam = key -> DhLodProvider.detail(key) == 0;
        var reads = new DhLodProvider.Read[]{
                new DhLodProvider.Read(near, ExternalLodEncoder.DB, done, 2),
                null,
                new DhLodProvider.Read(far, ExternalLodEncoder.DB, pending, 1),
                null
        };
        require(DhLodProvider.oldestReadyRead(reads, isSeam, 0, false) == 0,
                "A pending older regular read must not block a ready read");
        pending.complete(new Object());
        reads[0] = new DhLodProvider.Read(near, ExternalLodEncoder.DB, done, 3);
        require(DhLodProvider.oldestReadyRead(reads, isSeam, 0, false) == 2,
                "Refilling a lower slot with a fast read must not overtake an older ready d4 read");
        reads[3] = new DhLodProvider.Read(seam, ExternalLodEncoder.DB, done, 4);
        reads[0] = new DhLodProvider.Read(seam, ExternalLodEncoder.DIRTY, done, 5);
        require(DhLodProvider.oldestReadyRead(reads, isSeam, 2, false) == 3,
                "Prefer the oldest ready seam read while the seam still has its turn");
        require(DhLodProvider.oldestReadyRead(reads, isSeam, 3, false) == 2,
                "The oldest ready regular read must run after the seam reaches its fairness limit");

        reads[3] = null;
        reads[0] = new DhLodProvider.Read(seam, ExternalLodEncoder.DB, new CompletableFuture<>(), 6);
        require(DhLodProvider.oldestReadyRead(reads, isSeam, 0, true) < 0
                        && DhLodProvider.oldestReadyRead(reads, isSeam, 0, false) == 2,
                "An in-flight first seam has its short grace period, but regular work runs after it expires");

        var stats = new DhLodProvider.ReadStats(LongList.of(1, 0, 0, 0, 2), LongList.of(1, 0, 0, 0, 1),
                LongList.of(40, 0, 0, 0, 64));
        require(JsonWriter.encode(stats.asMap()).equals("""
                        {"startedByDetail":[1,0,0,0,2],"leasedByDetail":[1,0,0,0,1],"publishedPagesByDetail":[40,0,0,0,64]}"""),
                "DH per-detail probe must serialize numeric arrays in native detail order");
    }

    private static void checkDhBlockedReadProgress() {
        int[] order = new int[9];
        DhLodProvider.fillScanOrder(order, 0, 4);
        var queue = new DhLodProvider.ReadQueue(4);
        var updates = new LongLinkedOpenHashSet();
        long dirty = DhLodProvider.position(0, 0, 1);
        long leaf = DhLodProvider.position(4, -6, -5);
        queue.add(leaf, false);
        updates.add(dirty);
        var ready = DhLodProvider.ReadAvailability.READY;
        var wait = DhLodProvider.ReadAvailability.WAIT;
        require(queue.pollReady(order, updates, 1, 0, 0,
                (key, update, now) -> key == dirty ? wait : ready, key -> false) == leaf && updates.contains(dirty),
                "An in-flight dirty update must retain its notification and leave a slot for the strict leaf");

        queue.add(leaf, false);
        require(queue.pollReady(order, updates, 1, 4, 0,
                (key, update, now) -> key == leaf ? wait : ready, key -> false) == dirty,
                "An initial DB retry delay must leave a slot for a ready dirty update");
        updates.remove(dirty);
        require(queue.pollReady(order, updates, 1, 0, 0, (key, update, now) -> ready, key -> false) == leaf
                        && queue.isEmpty(),
                "A deferred strict leaf must stay queued exactly once");
    }

    private static void checkDhInterruptedPages() {
        long key = DhLodProvider.position(4, 9, 0);
        var progress = new DhLodProvider.PageProgress();
        require(progress.hasUnread(key), "A new native section must be eligible for initial streaming");
        progress.visit(key, 0);
        progress.visit(key, 63);
        var moving = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                624, 0, 4, 512, FarTerrainSettings.Source.DH, 1, 16);
        require(!DhLodProvider.inStrictRange(moving, 624, 0, 9216, 0, 4, 8192, ExternalLodProvider.View.MOVE_BLOCKS),
                "The fixture section must have left the initial read window");
        progress.retain(candidate -> DhLodProvider.inStrictRange(moving, 624, 0, 9216, 0, 4, 8192,
                ExternalLodProvider.View.KEEP_BLOCKS));
        require(progress.hasUnread(key) && progress.visited(key, 0) && progress.visited(key, 63)
                        && !progress.visited(key, 1),
                "Resuming a retained native section must skip acknowledged pages and keep every unread page");
        for (int page = 1; page < 63; page++) progress.visit(key, page);
        require(!progress.hasUnread(key), "Every examined page, including empty coverage, must complete the native section");
        progress.invalidate(key);
        require(progress.hasUnread(key) && !progress.visited(key, 0) && !progress.visited(key, 63),
                "A dirty native section must reconsider all previous pages even while still retained");
        progress.visit(key, 63);
        progress.retain(candidate -> false);
        require(progress.hasUnread(key) && !progress.visited(key, 63),
                "Leaving the retention window must clear prior page progress before the next visit");
    }

    private static void checkHeader(ByteBuffer segment) {
        try (var ring = new ExternalLodRing(segment.duplicate(), NONCE)) {
            var header = segment.slice(0, 256).order(ByteOrder.LITTLE_ENDIAN);
            require(header.getInt() == 0x444F4C56 && header.getInt() == 1, "Wrong VLOD magic/version");
            require(header.getLong() == NONCE, "Wrong session nonce");
            require(header.getInt() == 256 && header.getInt() == 1_114_112 && header.getInt() == 16, "Wrong ring dimensions");
            require(ExternalLodRing.TOTAL_BYTES == 17_826_048, "Wrong mapping size");
            for (int i = 28; i < header.limit(); i++) require(header.get(i) == 0, "Reserved ring header not cleared");
            require(ring.viewerStatus() == 0L && ring.consumed() == 0L && ring.published() == 0L, "Nonzero ring cursors");
        }
    }

    private static void checkVoxyRawFeedback(ByteBuffer segment) {
        try (var ring = new ExternalLodRing(segment.duplicate(), NONCE)) {
            var encoder = new ExternalLodEncoder(EXTERNAL_LOD);
            int epoch = 7;
            long tag = (long) epoch << 32;
            long reserve = ExternalLodRing.VOXY_PAGE_RESERVE;
            encoder.beginEpoch(7, epoch, ExternalLodEncoder.VOXY);
            require(encoder.configure(ring, "minecraft:overworld", -64, 384, 48), "Configure before raw credit");
            require(ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.CONFIGURING, "Wait for the Config lease");
            LONG.setRelease(segment, ExternalLodRing.CONSUMED, ring.published());
            require(ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.LEGACY, "Zero padding on an older viewer is supported");
            LONG.setRelease(segment, 144, tag | (192L << 20));
            for (int i = 0; i < ExternalLodRing.SLOT_COUNT; ++i) {
                require(ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.READY,
                        "Normal capacity must allow all sixteen slots");
                encoder.startPage(ExternalLodEncoder.UPSERT, 0, 0, i * 32, 0, 0, 32, 32, 32, 0);
                for (int col = 0; col < 1024; ++col) { encoder.startColumn(); encoder.endColumn(true); }
                encoder.finishPage();
                require(encoder.publishPage(ring), "Admission lost an ordinary slot");
            }
            LONG.setRelease(segment, 144, tag | (reserve * 16));
            require(ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.DRAINING, "Debit every outstanding page");
            LONG.setRelease(segment, 144, tag);
            LONG.setRelease(segment, ExternalLodRing.CONSUMED, ring.published());
            require(ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.RAW_LIMIT,
                    "Tagged exhaustion must not be mistaken for an older viewer");
            for (int i = 0; i < 4; ++i) {
                encoder.startPage(ExternalLodEncoder.REMOVE, 0, 0, i * 32, 0, 0, 32, 32, 32, 0);
                encoder.finishPage();
                require(encoder.publishPage(ring), "Movement removals cannot require upsert credit");
                LONG.setRelease(segment, 144, tag | (reserve * (i + 1) / 4));
                LONG.setRelease(segment, ExternalLodRing.CONSUMED, ring.published());
                require(ring.voxyFlow(epoch) == (i == 3 ? ExternalLodRing.VoxyFlow.DIRTY_ONLY : ExternalLodRing.VoxyFlow.RAW_LIMIT),
                        "After one full page of actual releases only a replacement may resume");
            }
            encoder.startPage(ExternalLodEncoder.UPSERT, 0, ExternalLodEncoder.DIRTY, 128, 0, 0, 32, 32, 32, 0);
            for (int col = 0; col < 1024; ++col) { encoder.startColumn(); encoder.endColumn(true); }
            encoder.finishPage();
            require(encoder.publishPage(ring) && ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.DRAINING,
                    "An in-flight update spends the reserved credit exactly once");
            LONG.setRelease(segment, 144, tag | (2 * reserve - 1));
            LONG.setRelease(segment, ExternalLodRing.CONSUMED, ring.published());
            require(ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.DIRTY_ONLY,
                    "One byte below two worst-case pages must still protect a replacement");
            LONG.setRelease(segment, 144, tag | (2 * reserve));
            require(ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.READY, "Fresh pages resume on actual headroom");
            LONG.setRelease(segment, 144, tag);
            encoder.beginEpoch(8, ++epoch, ExternalLodEncoder.VOXY);
            require(encoder.configure(ring, "minecraft:overworld", -64, 384, 48), "Raw limits cannot block a new world");
            LONG.setRelease(segment, ExternalLodRing.CONSUMED, ring.published());
            for (long stale : new long[]{tag | (192L << 20), 0L}) {
                LONG.setRelease(segment, 144, stale);
                require(ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.CONFIGURING, "Ignore stale and reset feedback");
            }
            LONG.setRelease(segment, 144, ((long) epoch << 32) | (2 * reserve));
            require(ring.voxyFlow(epoch) == ExternalLodRing.VoxyFlow.READY, "The matching epoch can resume");
        }
    }

    private static void checkFluidCornerNegotiation(ByteBuffer segment) {
        long[] capabilities = {0L, EXTERNAL_LOD, FLUID_CORNERS, EXTERNAL_LOD | FLUID_CORNERS};
        require(EXTERNAL_LOD == 1L << 28 && FLUID_CORNERS == 1L << 29, "External LOD capability bits changed");
        for (int n = 0; n < capabilities.length; n++) {
            try (var ring = new ExternalLodRing(segment.duplicate(), NONCE)) {
                var encoder = new ExternalLodEncoder(capabilities[n]);
                encoder.beginEpoch(7, 1, ExternalLodEncoder.DH);
                require(encoder.configure(ring, "minecraft:overworld", -64, 384, 512), "Could not configure DH");
                int flags = n == 3 ? 1 : 0;
                ByteBuffer header = record(segment, 0);
                require(header.get(7) == flags && header.getInt(0) == 52 + "minecraft:overworld".length(),
                        "Configure fluid corners requires both capability bits and the same record size");
                encoder.startPage(ExternalLodEncoder.UPSERT, 0, 0, 0, -64, 0, 8, 8, 384, 0);
                encoder.startColumn();
                // Exercise the serialization gate even when an internal appearance supplies bit 2.
                long barrier = encoder.appearance(Blocks.BARRIER.defaultBlockState());
                encoder.span(0, 1, ExternalLodEncoder.appearance((int) barrier, 4, 0), 0, 0x87);
                encoder.endColumn(true);
                for (int i = 1; i < 64; i++) {
                    encoder.startColumn();
                    encoder.endColumn(false);
                }
                encoder.finishPage();
                require(encoder.publishPage(ring), "Could not publish negotiated fluid metadata");
                ByteBuffer upsert = record(segment, 2);
                require(upsert.getInt(0) == RECORD_BYTES + 64 * Short.BYTES + 16 && upsert.get(7) == 0,
                        "Fluid corners changed the Upsert size or used its record flags");
                upsert.position(RECORD_BYTES + Short.BYTES);
                span(upsert, 0, 1, 1, 0, 0x87, flags * 4, 0);
            }
        }
    }

    private static void checkVoxy(ByteBuffer segment, boolean fluidCorners) throws Throwable {
        try (var ring = new ExternalLodRing(segment.duplicate(), NONCE)) {
            var encoder = new ExternalLodEncoder(EXTERNAL_LOD | (fluidCorners ? FLUID_CORNERS : 0));
            int solid = fluidCorners ? 4 : 0;
            encoder.beginEpoch(7, 1, ExternalLodEncoder.VOXY);
            require(encoder.configure(ring, "minecraft:overworld", -64, 384, 512), "Could not configure Voxy");
            ByteBuffer configure = record(segment, 0);
            require(configure.get(4) == 1 && configure.get(5) == 1 && configure.getInt(8) == 7
                    && configure.getInt(12) == 1 && configure.getLong(16) == 0L && configure.getInt(28) == -64
                    && configure.getShort(40) == 384 && configure.getInt(44) == 512
                    && configure.get(7) == (fluidCorners ? 1 : 0), "Configure fields");
            byte[] key = new byte[Short.toUnsignedInt(configure.getShort(48))];
            configure.position(52);
            configure.get(key);
            require(new String(key, StandardCharsets.UTF_8).equals("minecraft:overworld"), "Configure dimension");

            var water = Blocks.WATER.defaultBlockState();
            var stone = Blocks.STONE.defaultBlockState();
            var waterlogged = Blocks.OAK_STAIRS.defaultBlockState().setValue(BlockStateProperties.WATERLOGGED, true);
            long[] voxels = new long[32768];
            java.util.Arrays.fill(voxels, voxyValue(0, 0, 15));
            voxels[0] = voxyValue(99, 15, 0x87);
            voxels[1024] = voxyValue(77, 15, 0x35);
            voxels[2048] = voxyValue(77, 15, 0x35);
            voxels[3072] = voxyValue(13, 15, 0x39);
            voxels[2] = voxyValue(100, 15, 0x87);
            voxels[1026] = voxels[2050] = voxyValue(101, 15, 0x35);
            voxels[3074] = voxyValue(102, 15, 0x35);
            voxels[4098] = voxyValue(103, 15, 0x3b);

            long pos = (2L << 60) | (255L << 52) | (0xfffffdL << 28) | (0xfffffeL << 4);
            require(VoxyLodProvider.detail(pos) == 2 && VoxyLodProvider.x(pos) == -2
                    && VoxyLodProvider.y(pos) == -1 && VoxyLodProvider.z(pos) == -3, "Voxy signed position layout");
            encoder.startPage(ExternalLodEncoder.UPSERT, 2, ExternalLodEncoder.DIRTY,
                    -256, -128, -384, 32, 32, 128, 0xdb);
            VoxyLodProvider.encodeColumns(encoder, voxels, 2, (target, id) -> switch (id) {
                case 99 -> target.appearance(stone);
                case 77 -> target.appearance(water);
                case 13 -> target.appearance(waterlogged);
                case 100 -> target.appearance(Blocks.BARRIER.defaultBlockState());
                case 101 -> target.appearance(water.setValue(LiquidBlock.LEVEL, 4));
                case 102 -> target.appearance(water.setValue(LiquidBlock.LEVEL, 1));
                case 103 -> target.appearance(McTerrain.shortGrass().defaultBlockState());
                default -> target.appearance(Blocks.AIR.defaultBlockState());
            }, (target, id) -> target.biome(id == 15 ? "example:modded_ocean" : null));
            encoder.finishPage();
            require(encoder.publishPage(ring), "Couldn't publish Voxy page");
            require(ring.published() == 3, "Dictionary must arrive before page");
            ByteBuffer dictionary = record(segment, 1);
            require(dictionary.get(4) == 2 && dictionary.get(7) == 0 && dictionary.getLong(16) == 1
                    && dictionary.getShort(42) == 8, "Expected seven states and one biome");
            dictionary.position(RECORD_BYTES);
            require(dictionaryKey(dictionary).equals("minecraft:stone"), "Missing stone key");
            require(dictionaryKey(dictionary).equals("example:modded_ocean"), "Missing namespaced biome");
            require(dictionaryKey(dictionary).equals("minecraft:water[level=0]"), "Water state lost properties");
            String stairs = dictionaryKey(dictionary);
            require(stairs.equals("minecraft:oak_stairs[facing=north,half=bottom,shape=straight,waterlogged=true]"),
                    "Stairs state lost properties: " + stairs);
            ByteBuffer page = record(segment, 2);
            require(page.get(4) == 3 && page.get(5) == 1 && page.get(6) == 2 && page.get(7) == 2
                    && page.getLong(16) == 2 && page.getInt(24) == -256 && page.getInt(28) == -128
                    && page.getInt(32) == -384 && page.getInt(44) == 0xdb, "Voxy full-resolution page header");
            page.position(RECORD_BYTES);
            require(page.getShort() == 4, "Voxy column lost spans");
            span(page, 0, 4, 1, 1, 0x87, 1 | solid, 0);
            span(page, 4, 12, 2, 1, 0x35, 2, 3584);
            span(page, 12, 16, 3, 1, 0x39, 3, 3584);
            span(page, 16, 128, 0, 0, 15, 0, 0);
            require(page.getShort() == 1, "Known Voxy air has explicit lighting");
            span(page, 0, 128, 0, 0, 15, 0, 0);
            require(page.getShort() == 5, "Voxy merged distinct flowing levels");
            span(page, 0, 4, 4, 1, 0x87, solid, 0);
            span(page, 4, 12, 5, 1, 0x35, 2, 1820);
            span(page, 12, 16, 6, 1, 0x35, 2, 3186);
            span(page, 16, 20, 7, 1, 0x3b, 1, 0);
            span(page, 20, 128, 0, 0, 15, 0, 0);

            encoder.startPage(ExternalLodEncoder.REMOVE, 2, 0, -256, -128, -384, 32, 32, 128, 0);
            encoder.finishPage();
            require(encoder.publishPage(ring), "Couldn't release the Voxy section's coverage");
            ByteBuffer removed = record(segment, 3);
            require(removed.getInt(0) == RECORD_BYTES && removed.get(4) == 4 && removed.get(5) == 1
                    && removed.get(6) == 2 && removed.getLong(16) == 3 && removed.getInt(24) == -256
                    && removed.getInt(28) == -128 && removed.getInt(32) == -384, "Remove changed the original section key");

            encoder.beginEpoch(7, 2, ExternalLodEncoder.BUILTIN);
            require(encoder.configure(ring, "minecraft:overworld", -64, 384, 512), "Couldn't return to built-in terrain");
            ByteBuffer builtin = record(segment, 4);
            require(builtin.get(4) == 1 && builtin.get(5) == 0 && builtin.getInt(8) == 7 && builtin.getInt(12) == 2
                    && builtin.getLong(16) == 0 && builtin.get(7) == 0,
                    "Same-world built-in handoff must open an unflagged epoch");
        }
    }

    private static void checkVoxyModelNegotiation(ByteBuffer segment) {
        long models = ControlSharedMemory.CAP_EXTERNAL_LOD_VOXY_MODELS;
        require(models == 1L << 30, "Wrong Voxy model capability bit");
        for (long caps : new long[]{0, EXTERNAL_LOD, models, EXTERNAL_LOD | models, EXTERNAL_LOD | models | FLUID_CORNERS}) {
            for (int source : new int[]{ExternalLodEncoder.BUILTIN, ExternalLodEncoder.VOXY, ExternalLodEncoder.DH}) {
                try (var ring = new ExternalLodRing(segment.duplicate(), NONCE)) {
                    var encoder = new ExternalLodEncoder(caps);
                    encoder.beginEpoch(7, 3, source, true);
                    require(encoder.configure(ring, "minecraft:overworld", -64, 384, 512), "Could not configure source");
                    int expected = source != ExternalLodEncoder.BUILTIN && (caps & FLUID_CORNERS) != 0 ? 1 : 0;
                    if (source == ExternalLodEncoder.VOXY && (caps & (EXTERNAL_LOD | models)) == (EXTERNAL_LOD | models)) {
                        expected |= ExternalLodEncoder.CONFIGURE_VOXY_MODELS;
                    }
                    require(record(segment, 0).get(7) == expected, "Voxy model flag escaped capability or source gate");
                    if ((expected & ExternalLodEncoder.CONFIGURE_VOXY_MODELS) == 0) {
                        try {
                            encoder.startVoxyRecord(ring, ExternalLodEncoder.VOXY_MODEL);
                            throw new AssertionError("An old receiver could be sent a Voxy model");
                        } catch (IllegalStateException gated) {
                            require(ring.published() == 1, "Rejected model changed the ring");
                        }
                    }
                }
            }
        }
    }

    private static void checkDh(ByteBuffer segment, boolean fluidCorners) throws Throwable {
        try (var ring = new ExternalLodRing(segment.duplicate(), NONCE)) {
            var encoder = new ExternalLodEncoder(EXTERNAL_LOD | (fluidCorners ? FLUID_CORNERS : 0));
            int solid = fluidCorners ? 4 : 0;
            encoder.beginEpoch(8, 2, ExternalLodEncoder.DH);
            require(encoder.configure(ring, "minecraft:the_nether", -64, 384, 256), "Could not configure DH");
            long key = DhLodProvider.position(8, -7, -5);
            require(DhLodProvider.detail(key) == 8 && DhLodProvider.x(key) == -7
                    && DhLodProvider.z(key) == -5, "DH position lost a signed coordinate or native root detail");
            var raw = LongArrayList.of(dhValue(5, 100, 23, 0x6f), dhValue(4, 70, 30, 0x06),
                    dhValue(3, 14, 56, 0xb0), dhValue(2, 0, 14, 0x00));
            var noSpans = new LongArrayList();
            encoder.startPage(ExternalLodEncoder.UPSERT, 8, ExternalLodEncoder.DB, -2048, -64, -4096, 8, 8, 384, 0);
            require(DhLodProvider.encodeColumn(encoder, raw, DH_SURFACE, -64, 384, ExternalLodContract::dhAppearance,
                    id -> encoder.biome("example:deep_river")), "DH layered column uncovered");
            require(DhLodProvider.encodeColumn(encoder, noSpans, DH_SURFACE, -64, 384, (target, id) -> 0, id -> 0),
                    "DH generated empty column should cover");
            var flowing = LongArrayList.of(dhValue(9, 4, 1, 0xa7), dhValue(8, 3, 1, 0xa6),
                    dhValue(7, 1, 2, 0xa6), dhValue(6, 0, 1, 0xa5));
            require(DhLodProvider.encodeColumn(encoder, flowing, DH_SURFACE, -64, 384, ExternalLodContract::dhAppearance,
                    id -> encoder.biome("example:deep_river")), "DH dropped water adjacent to an invisible solid");
            require(!DhLodProvider.encodeColumn(encoder, noSpans, DH_INHERITED, -64, 384,
                    (target, id) -> 0, id -> 0), "A missing inherited column must keep coarse coverage available");
            require(!DhLodProvider.encodeColumn(encoder, LongArrayList.of(0), DH_INHERITED, -64, 384,
                    (target, id) -> 0, id -> 0), "DH's empty packed point did not supply inherited coverage");
            require(DhLodProvider.encodeColumn(encoder, raw, DH_INHERITED, -64, 384, ExternalLodContract::dhAppearance,
                    id -> encoder.biome("example:deep_river")), "Valid inherited terrain must keep its native spans");
            for (int i = 6; i < 64; i++) {
                require(!DhLodProvider.encodeColumn(encoder, noSpans, DH_UNGENERATED, -64, 384, (target, id) -> 0, id -> 0),
                        "Missing DH column falsely marked as covered");
            }
            encoder.finishPage();
            require(encoder.publishPage(ring), "Couldn't publish DH page");
            ByteBuffer page = record(segment, 2);
            require(page.get(4) == 3 && page.get(5) == 2 && page.get(6) == 8 && page.get(7) == 1
                    && page.getShort(36) == 8 && page.getShort(38) == 8 && page.getShort(40) == 384,
                    "Wrong DH page dimensions or flags");
            page.position(RECORD_BYTES);
            require(page.getShort() == 4, "DH lost vertical intervals");
            span(page, 0, 14, 1, 1, 0x00, 1 | solid, 0);
            span(page, 14, 70, 2, 1, 0xb0, 1 | solid, 0);
            span(page, 70, 100, 3, 1, 0x06, 2, 3584);
            span(page, 100, 123, 0, 1, 0x6f, 0, 0);
            require(page.getShort() == 0 && page.getShort() == 4, "DH lost a known empty or layered column");
            span(page, 0, 1, 4, 1, 0xa5, solid, 0);
            span(page, 1, 3, 5, 1, 0xa6, 2, 1820);
            span(page, 3, 4, 6, 1, 0xa6, 2, 3186);
            span(page, 4, 5, 7, 1, 0xa7, 3, 3584);
            require(Short.toUnsignedInt(page.getShort()) == 0xffff && Short.toUnsignedInt(page.getShort()) == 0xffff,
                    "An empty inherited column must encode no coverage");
            require(page.getShort() == 4, "Valid inherited terrain lost its four original span boundaries");
            span(page, 0, 14, 1, 1, 0x00, 1 | solid, 0);
            span(page, 14, 70, 2, 1, 0xb0, 1 | solid, 0);
            span(page, 70, 100, 3, 1, 0x06, 2, 3584);
            span(page, 100, 123, 0, 1, 0x6f, 0, 0);
            require(Short.toUnsignedInt(page.getShort()) == 0xffff, "Ungenerated column unexpectedly covered");
        }
    }

    private static void checkDhAirCeilings(ByteBuffer segment) throws Throwable {
        try (var ring = new ExternalLodRing(segment.duplicate(), NONCE)) {
            var encoder = new ExternalLodEncoder(EXTERNAL_LOD);
            encoder.beginEpoch(9, 1, ExternalLodEncoder.DH);
            encoder.startPage(ExternalLodEncoder.UPSERT, 8, ExternalLodEncoder.DB, 0, -64, 0, 8, 8, 384, 0);
            // The pinned server populated [217,385) with lit air in section key 14.
            // DH's coarse update also combines full chunk air and rough surface air up to 448.
            var fullChunk = LongArrayList.of(dhValue(5, 217, 168, 0x0f), dhValue(4, 215, 2, 0x29),
                    dhValue(3, 209, 6, 0x6b));
            var rough = LongArrayList.of(dhValue(5, 217, 231, 0x0e), dhValue(4, 215, 2, 0x29));
            var mixed = LongArrayList.of(dhValue(5, 385, 63, 0x0f), dhValue(5, 217, 168, 0x0d),
                    dhValue(4, 215, 2, 0x29));
            var upperWater = LongArrayList.of(dhValue(5, 384, 1, 0x0f), dhValue(4, 383, 1, 0x07));
            var paddingOnly = LongArrayList.of(dhValue(5, 384, 1, 0x0f));
            for (var column : List.of(fullChunk, rough, mixed, upperWater, paddingOnly)) {
                require(DhLodProvider.encodeColumn(encoder, column, DH_SURFACE, -64, 384, ExternalLodContract::dhAppearance,
                        id -> encoder.biome("minecraft:ocean")), "Known DH column lost coverage");
            }
            for (int i = 5; i < 64; i++) {
                require(!DhLodProvider.encodeColumn(encoder, paddingOnly, DH_UNGENERATED, -64, 384,
                        ExternalLodContract::dhAppearance, id -> 0), "Top padding falsely asserted column coverage");
            }
            encoder.finishPage();
            require(encoder.publishPage(ring), "Could not publish a DH page with native air ceilings");
            ByteBuffer page = record(segment, 1);
            page.position(RECORD_BYTES);
            require(page.getShort() == 3, "Full chunk DH air ceiling discarded legal terrain");
            span(page, 209, 215, 1, 1, 0x6b, 1, 0);
            span(page, 215, 217, 2, 1, 0x29, 2, 3584);
            span(page, 217, 384, 0, 1, 0x0f, 0, 0);
            require(page.getShort() == 2, "Rough surface DH air ceiling discarded legal water");
            span(page, 215, 217, 2, 1, 0x29, 2, 3584);
            span(page, 217, 384, 0, 1, 0x0e, 0, 0);
            require(page.getShort() == 2, "Mixed DH ceilings retained a span outside the world");
            span(page, 215, 217, 2, 1, 0x29, 2, 3584);
            span(page, 217, 384, 0, 1, 0x0d, 0, 0);
            require(page.getShort() == 1, "Water at the top legal block was removed");
            span(page, 383, 384, 2, 1, 0x07, 2, 3584);
            require(page.getShort() == 0 && Short.toUnsignedInt(page.getShort()) == 0xffff,
                    "Empty generated and uncovered DH columns became interchangeable");

            assertDhRejected(encoder, LongArrayList.of(dhValue(4, 383, 2, 0x0f)), "out-of-bounds water");
            assertDhRejected(encoder, LongArrayList.of(dhValue(3, 370, 78, 0x0f)), "out-of-bounds solid");
            assertDhRejected(encoder, LongArrayList.of(dhValue(6, 383, 2, 0x0f)), "non-air invisible state");
            assertDhRejected(encoder, LongArrayList.of(dhValue(5, 217, 169, 0x0f)), "unrecognized air ceiling");
            assertDhRejected(encoder, LongArrayList.of(dhValue(5, 384, 64, 0x0f), dhValue(5, 217, 168, 0x0f)),
                    "overlapping raw spans above build height");
        }
    }

    private static long dhAppearance(ExternalLodEncoder encoder, int id) {
        var block = switch (id) {
            case 9 -> Blocks.OAK_STAIRS.defaultBlockState().setValue(BlockStateProperties.WATERLOGGED, true);
            case 8 -> Blocks.WATER.defaultBlockState().setValue(LiquidBlock.LEVEL, 1);
            case 7 -> Blocks.WATER.defaultBlockState().setValue(LiquidBlock.LEVEL, 4);
            case 6 -> Blocks.BARRIER.defaultBlockState();
            case 4 -> Blocks.WATER.defaultBlockState();
            case 3 -> Blocks.GRAVEL.defaultBlockState();
            case 2 -> Blocks.BEDROCK.defaultBlockState();
            default -> Blocks.AIR.defaultBlockState();
        };
        return DhLodProvider.paletteAppearance(encoder, block);
    }

    private static void assertDhRejected(ExternalLodEncoder encoder, LongArrayList column, String description) throws Throwable {
        encoder.startPage(ExternalLodEncoder.UPSERT, 8, ExternalLodEncoder.DB, 0, -64, 0, 8, 8, 384, 0);
        try {
            DhLodProvider.encodeColumn(encoder, column, DH_SURFACE, -64, 384, ExternalLodContract::dhAppearance, id -> 0);
            throw new AssertionError("Accepted DH " + description);
        } catch (IllegalArgumentException expected) {
            encoder.discardPage();
        }
    }

    private static void checkSpsc(ByteBuffer segment) throws Exception {
        try (var ring = new ExternalLodRing(segment.duplicate(), NONCE)) {
            int records = 10_000;
            for (int i = 0; i < 16; i++) publishCounter(ring, i);
            require(ring.claim() == null && ring.fullPolls() == 1, "Backpressure allowed a mapped slot overwrite");
            var failure = new AtomicReference<Throwable>();
            Thread reader = startDaemon(() -> {
                try {
                    for (int i = 0; i < records; i++) {
                        while ((long) LONG.getAcquire(segment, 64) <= i) {
                            if (Thread.interrupted()) return;
                            Thread.onSpinWait();
                        }
                        ByteBuffer slot = record(segment, i);
                        require(slot.getInt(0) == 48 && slot.getLong(16) == i, "Partial or overwritten slot " + i);
                        LONG.setRelease(segment, 128, (long) i + 1);
                    }
                    LONG.setRelease(segment, 136, (5L << 32) | 1L | 2L);
                } catch (Throwable error) {
                    failure.set(error);
                }
            });
            long expires = System.nanoTime() + TimeUnit.SECONDS.toNanos(8);
            for (int i = 16; i < records; i++) {
                while (!publishCounter(ring, i)) {
                    if (failure.get() != null || System.nanoTime() >= expires) {
                        reader.interrupt();
                        reader.join();
                        throw new AssertionError("SPSC consumer stalled", failure.get());
                    }
                    Thread.onSpinWait();
                }
            }
            reader.join(8_000);
            require(!reader.isAlive() && failure.get() == null && ring.consumed() == records, "SPSC consumer failed");
            require(ring.viewerStatus() == ((5L << 32) | 3L), "Viewer status was not published atomically");
        }
    }

    private static boolean publishCounter(ExternalLodRing ring, long sequence) {
        ByteBuffer slot = ring.claim();
        if (slot == null) return false;
        slot.putInt(RECORD_BYTES).putLong(16, sequence).position(RECORD_BYTES);
        ring.commit(slot);
        return true;
    }

    private static void checkOwnership() {
        var automatic = FarTerrainSettings.Source.AUTO;
        var builtin = FarTerrainSettings.Source.BUILTIN;
        require(ExternalLodStream.pausesBuiltinPrefetch(true, automatic, ExternalLodEncoder.DH),
                "An applied external layout should pause built-in prefetch");
        require(!ExternalLodStream.pausesBuiltinPrefetch(true, builtin, ExternalLodEncoder.DH),
                "An explicit return to the built-in source must restart prefetch before the old layout retires");
        require(!ExternalLodStream.pausesBuiltinPrefetch(true, automatic, ExternalLodEncoder.BUILTIN),
                "An unavailable external source must restart built-in prefetch before the old layout retires");
        require(!ExternalLodStream.pausesBuiltinPrefetch(false, automatic, ExternalLodEncoder.VOXY),
                "An external source without an applied layout should leave built-in prefetch running");
        require(ExternalLodStream.appliedSource(1L) == 0, "Mapping acknowledgment alone suppressed native rendering");
        require(ExternalLodStream.appliedSource(3L) == 1 && ExternalLodStream.appliedSource(5L) == 2,
                "Committed external sources not recognized");
        require(ExternalLodStream.appliedSource(7L) == 0 && ExternalLodStream.appliedSource(0x80000003L) == 0,
                "Ambiguous or failed layout suppressed native rendering");
        ExternalLodHooks.nativeOwnership(true);
        require(ExternalLodHooks.skipDhDraw() && ExternalLodHooks.skipVoxyDraw(), "Native draws still enabled");
        ExternalLodHooks.nativeOwnership(false);
        require(!ExternalLodHooks.skipDhDraw() && !ExternalLodHooks.skipVoxyDraw(), "Native rendering did not restore");
    }

    private static void checkMemoryPressure() {
        int voxy = ExternalLodEncoder.VOXY, dh = ExternalLodEncoder.DH;
        long pending = (5L << 32) | 9L;
        long applied = pending | ExternalLodRing.DH_APPLIED;
        require(ExternalLodRing.MEMORY_PRESSURE == 8L && !ExternalLodStream.Status.EMPTY.memoryPressure(),
                "Pressure flag must use bit 3 and start clear");
        require(ExternalLodStream.appliedSource(pending) == ExternalLodEncoder.BUILTIN
                && ExternalLodStream.memoryPressure(pending, 5, voxy), "Pressure must not transfer ownership");
        require(ExternalLodStream.appliedSource(applied) == dh && ExternalLodStream.memoryPressure(applied, 5, dh),
                "Committed source remains active during pressure");
        require(!ExternalLodStream.memoryPressure(applied, 6, dh)
                && !ExternalLodStream.memoryPressure(applied, 5, voxy)
                && !ExternalLodStream.memoryPressure(pending, 5, ExternalLodEncoder.BUILTIN)
                && !ExternalLodStream.memoryPressure(applied | ExternalLodRing.VOXY_APPLIED, 5, dh)
                && !ExternalLodStream.memoryPressure(applied | ExternalLodRing.STREAM_ERROR, 5, dh)
                && !ExternalLodStream.memoryPressure(applied & ~ExternalLodRing.MAPPED, 5, dh)
                && !ExternalLodStream.memoryPressure(applied & ~ExternalLodRing.MEMORY_PRESSURE, 5, dh),
                "Stale, ambiguous, failed, detached and legacy layouts must not warn");
        var automatic = FarTerrainSettings.Source.AUTO;
        require(ExternalLodStream.pressureNotice(automatic, voxy, true, true).contains("减小远景半径")
                && ExternalLodStream.pressureNotice(automatic, dh, true, false).contains("Distant Horizons")
                && ExternalLodStream.pressureNotice(FarTerrainSettings.Source.DH, dh, true, true).contains("显存")
                && ExternalLodStream.pressureNotice(FarTerrainSettings.Source.VOXY, voxy, true, false).contains("radius")
                && ExternalLodStream.pressureNotice(FarTerrainSettings.Source.BUILTIN, voxy, true, true) == null
                && ExternalLodStream.pressureNotice(FarTerrainSettings.Source.DH, voxy, true, true) == null
                && ExternalLodStream.pressureNotice(automatic, dh, false, false) == null,
                "Localized radius guidance only applies to the selected pressured provider");
    }

    private static void checkConcurrentWriters() throws Exception {
        var stamp = new TestStamp();
        var entered = new CountDownLatch(2);
        var done = new CountDownLatch(1);
        long initial = stamp.get();
        Runnable concurrentWrite = () -> {
            ExternalLodHooks.startWrite(TestStamp.HANDLE, stamp);
            entered.countDown();
            try {
                done.await();
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
            } finally {
                ExternalLodHooks.endWrite(TestStamp.HANDLE, stamp);
            }
        };
        try (var workerA = new AutoThread(concurrentWrite); var workerB = new AutoThread(concurrentWrite)) {
            require(entered.await(5, TimeUnit.SECONDS), "Could not enter concurrent writers");
            long overlap = stamp.get();
            require((int) overlap == 2 && !ExternalLodHooks.stable(overlap, overlap), "Concurrent writes look stable");
            done.countDown();
            workerA.thread.join();
            workerB.thread.join();
        }
        long valid = stamp.get();
        require(!ExternalLodHooks.stable(initial, valid) && ExternalLodHooks.stable(valid, valid),
                "Snapshot stamp failed to detect writes");
    }

    private static void checkWaterHeight() {
        require(WaterCapture.calibrateHeight(8f / 9f, true) == 0.875f, "Open source water must be at 14/16");
        require(WaterCapture.calibrateHeight(1f, true) == 1f, "Upper water must keep the internal layer full");
        require(WaterCapture.calibrateHeight(3f / 9f, false) == 3f / 9f, "Flowing water was flattened");
        var origin = new BlockPos(-16, -63, -16);
        var source = Blocks.WATER.defaultBlockState();
        var flowing = source.setValue(LiquidBlock.LEVEL, 4);
        var fixture = new WaterFixture(Map.of(origin, flowing, origin.west(), Blocks.BARRIER.defaultBlockState(),
                origin.north().west(), source, origin.east(), source, origin.south(), McTerrain.shortGrass().defaultBlockState()));
        var fluid = flowing.getFluidState();
        var corners = WaterCapture.corners(fixture, origin, fluid);
        float east = (4f / 9f + 10f * 0.875f) / 13f;
        require(Math.abs(corners[0] - 2f / 9f) < 0.000001f && Math.abs(corners[1] - east) < 0.000001f,
                "Flowing water corner must exclude a dry solid and an isolated diagonal, with source weight ten");
        var cell = new WaterCapture.Cell(origin, fluid, false, Vec3.ZERO, 0, 0, 0, 0, 0, 0, false, corners);
        require(WaterCapture.exportedVertexY(cell, 0.999f, 1.5f, 0.001f) == 1 + corners[1]
                && WaterCapture.exportedVertexY(cell, 1, 1.75f, 0) == 1 + corners[1]
                && WaterCapture.exportedVertexY(cell, 0, 1.001f, 0) == 1.001f,
                "Exported flowing top and side vertices must share the computed corner and preserve the bottom");
    }

    private record WaterFixture(Map<BlockPos, BlockState> blocks) implements TestBlocks {
        @Override public BlockState getBlockState(BlockPos p) { return blocks.getOrDefault(p, Blocks.AIR.defaultBlockState()); }
        @Override public FluidState getFluidState(BlockPos p) { return getBlockState(p).getFluidState(); }
        @Override public BlockEntity getBlockEntity(BlockPos p) { return null; }
        @Override public int getHeight() { return 384; }
    }

    private static void checkColdVoxyIngest() throws Throwable {
        var pending = new VoxyClientIngest.PendingSections(2);
        pending.offer(15, 1L << 30);
        pending.offer(15, 1L << 30);
        pending.offer(15, 1L << 63);
        pending.offer(27, VoxyClientIngest.PendingSections.mask(64));
        pending.offer(39, 1);
        require(pending.size() == 2 && pending.wasSaturated(), "Voxy cold queue dropped its saturation signal");
        require(pending.firstColumn() == 15 && pending.nearestSection(15, 63) == 63, "Section index 63 was truncated");
        pending.complete(15, 63);
        require(pending.firstColumn() == 27 && pending.nearestSection(15, 60) == 30, "Repeated edits duplicated work");
        pending.complete(15, 30);
        require(pending.size() == 1, "Completed column remained pending");
        pending.clear();
        require(pending.isEmpty() && !pending.wasSaturated(), "Old Voxy world kept pending chunk requests");

        var defaults = McFixtures.worldLookup().lookupOrThrow(Registries.BIOME);
        var biomes = new MappedRegistry<Biome>(Registries.BIOME, Lifecycle.stable());
        defaults.listElements().forEach(biome -> Registry.register(biomes, biome.key(), biome.value()));
        biomes.freeze();
        var live = new TestWorld(biomes).section();
        live.setBlockState(1, 2, 3, Blocks.STONE.defaultBlockState());
        var snapshot = McWorld.snapshot(live);
        live.setBlockState(1, 2, 3, Blocks.WATER.defaultBlockState());
        require(snapshot.getBlockState(1, 2, 3).is(Blocks.STONE), "Voxy worker snapshot shared a mutable live palette");
        var liveLight = new DataLayer();
        liveLight.set(1, 2, 3, 7);
        var raw = MethodHandles.lookup().findStatic(ExternalLodContract.class, "captureVoxyArgs",
                MethodType.methodType(boolean.class, Object.class, LevelChunkSection.class,
                        int.class, int.class, int.class, DataLayer.class, DataLayer.class));
        var observation = new IngestObservation();
        require(VoxyClientIngest.submitRaw(raw, observation, snapshot, -7, 12, -9, null, liveLight, null),
                "Voxy raw call did not accept an absent block-light layer");
        liveLight.set(1, 2, 3, 1);
        require(observation.block == null && observation.sky.get(1, 2, 3) == 7,
                "Voxy worker snapshot shared mutable input light");
        require(VoxyClientIngest.submitRaw(raw, observation, snapshot, -7, 12, -9, liveLight, null, null)
                        && observation.block != liveLight && observation.block.get(1, 2, 3) == 1
                        && observation.sky == null,
                "Voxy raw call did not accept an absent sky-light layer");

        var ticket = VoxyClientIngest.watch(snapshot, new Object());
        var started = new CountDownLatch(1);
        var complete = new CountDownLatch(1);
        try (var unrelated = new AutoThread(() -> {
            VoxyClientIngest.started(live);
            VoxyClientIngest.finished();
        })) {
            unrelated.thread.join();
        }
        require(!ticket.done, "A native job consumed the bridge snapshot ticket");
        try (var ingest = new AutoThread(() -> {
            VoxyClientIngest.started(snapshot);
            started.countDown();
            try {
                complete.await();
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
            } finally {
                VoxyClientIngest.finished();
            }
        })) {
            require(started.await(5, TimeUnit.SECONDS) && !ticket.done, "Voxy finished before native conversion ended");
            complete.countDown();
            ingest.thread.join();
        }
        require(ticket.done, "Completed native voxel conversion did not return the bridge ticket");
    }

    private static boolean captureVoxyArgs(Object receiver, LevelChunkSection section, int x, int y, int z,
                                           DataLayer block, DataLayer sky) {
        var observation = (IngestObservation) receiver;
        require(section.getBlockState(1, 2, 3).is(Blocks.STONE) && x == -7 && y == 12 && z == -9,
                "Voxy raw call sent the wrong section or coordinates");
        observation.block = block;
        observation.sky = sky;
        return true;
    }

    private static final class IngestObservation {
        DataLayer block;
        DataLayer sky;
    }

    private static void checkSettings(Path directory) throws Exception {
        Files.createDirectories(directory);
        Path json = directory.resolve("external-lod-settings.json");
        Files.writeString(json, "{\"enabled\":true}");
        require(FarTerrainSettings.read(json).source() == FarTerrainSettings.Source.AUTO, "Legacy settings lost Auto default");
        FarTerrainSettings.DEFAULT.withSource(FarTerrainSettings.Source.DH).withRadius(384).save(json);
        var config = FarTerrainSettings.read(json);
        require(config.source() == FarTerrainSettings.Source.DH && config.radius() == 384, "Explicit source did not persist");
    }

    private static ByteBuffer record(ByteBuffer segment, long n) {
        return segment.slice(Math.toIntExact(ExternalLodRing.slotOffset(n)), ExternalLodRing.SLOT_BYTES).order(ByteOrder.LITTLE_ENDIAN);
    }

    private static String dictionaryKey(ByteBuffer record) {
        record.getInt();
        record.get();
        require(record.get() == 0, "Dictionary reserved byte");
        byte[] text = new byte[Short.toUnsignedInt(record.getShort())];
        record.get(text);
        return new String(text, StandardCharsets.UTF_8);
    }

    private static void span(ByteBuffer in, int lo, int hi, int state, int biome, int light, int flags, int waterTop) {
        int actualLo = in.getShort(), actualHi = in.getShort(), actualState = in.getInt(), actualBiome = in.getInt();
        int actualLight = Byte.toUnsignedInt(in.get()), actualFlags = Byte.toUnsignedInt(in.get()), actualWater = in.getShort();
        require(actualLo == lo && actualHi == hi && actualState == state && actualBiome == biome
                && actualLight == light && actualFlags == flags && actualWater == waterTop,
                "Incorrect span %d..%d. Found %d..%d state=%d biome=%d light=%02x flags=%d water=%d".formatted(
                        lo, hi, actualLo, actualHi, actualState, actualBiome, actualLight, actualFlags, actualWater));
    }

    private static long voxyValue(int block, int biome, int light) {
        return (long) light << 56 | (long) biome << 47 | (long) block << 27;
    }

    private static long dhValue(int id, int lo, int height, int light) {
        return (long) light << 56 | (long) lo << 44 | (long) height << 32 | id;
    }

    private static void require(boolean condition, String problem) {
        if (!condition) throw new AssertionError(problem);
    }

    private static final class TestStamp {
        static final VarHandle HANDLE = ExternalLodHooks.writeStamp(MethodHandles.lookup());
        private volatile long voxGlint$writeStamp;
        long get() { return (long) HANDLE.getAcquire(this); }
    }

    private static Thread startDaemon(Runnable work) {
        Thread thread = new Thread(work);
        thread.setDaemon(true);
        thread.start();
        return thread;
    }

    private record AutoThread(Thread thread) implements AutoCloseable {
        AutoThread(Runnable work) { this(startDaemon(work)); }
        @Override public void close() { thread.interrupt(); }
    }
}
