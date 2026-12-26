package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Field;
import java.util.function.BooleanSupplier;

import net.minecraft.client.multiplayer.ClientLevel;

interface ExternalLodProvider extends AutoCloseable {
    int source();
    Object identity();
    void move(View view);
    boolean prepare(ExternalLodEncoder encoder) throws Throwable;
    boolean obsolete();
    void finish(boolean published);
    long dbReads();
    default long activeReads() { return 0; }
    long dirtyReads();
    long missing();
    long rejected();
    long retries();
    long droppedNotifications();
    default long remoteRequests() { return 0; }

    @Override
    void close();

    record View(ClientLevel level, int scene, String dimension, int minY, int height,
                int x, int z, int near, int radius, FarTerrainSettings.Source selected, int resources,
                int strictMaxVoxel) {
        static final int MOVE_BLOCKS = 128;
        static final int KEEP_BLOCKS = 256;

        boolean sameConfiguration(View other, int source) {
            return other != null && level == other.level && scene == other.scene && resources == other.resources
                    && radius == other.radius && selected == other.selected && near == other.near
                    && switch (source) {
                        case ExternalLodEncoder.DH -> strictMaxVoxel == other.strictMaxVoxel;
                        case ExternalLodEncoder.VOXY -> voxyStrictDetail() == other.voxyStrictDetail();
                        default -> true;
                    };
        }

        int voxyStrictDetail() {
            return switch (strictMaxVoxel) {
                case 4 -> 2;
                case 8 -> 3;
                default -> -1;
            };
        }

        int distance(int originX, int originZ, int width) {
            int dx = Math.max(originX - x, x - (originX + width - 1));
            int dz = Math.max(originZ - z, z - (originZ + width - 1));
            return Math.max(0, Math.max(dx, dz));
        }

        int reach(int detail, int maxDetail) {
            if (detail == maxDetail) return radius * 16;
            return Math.min(radius * 16, near * 16 + (128 << detail));
        }
    }

    /**
     * Producer threads only write section keys. After a bounded overflow the consumer reindexes
     * the requested area, refreshing already published data as well as initial DB keys.
     */
    final class DirtyKeys {
        private static final int MAX_KEYS = 8192;
        private LongLinkedOpenHashSet incoming = new LongLinkedOpenHashSet();
        private boolean overflow;
        private long dropped;

        synchronized void add(long key) {
            if (incoming.size() < MAX_KEYS || incoming.contains(key)) incoming.add(key);
            else {
                overflow = true;
                dropped++;
            }
        }

        synchronized boolean pending(long key) {
            return overflow || incoming.contains(key);
        }

        synchronized LongLinkedOpenHashSet drain(LongLinkedOpenHashSet reuse) {
            LongLinkedOpenHashSet copy = incoming;
            incoming = reuse;
            return copy;
        }

        synchronized boolean takeOverflow() {
            boolean value = overflow;
            overflow = false;
            return value;
        }

        synchronized long dropped() { return dropped; }
    }

    abstract class Adapter implements ExternalLodProvider {
        final DirtyKeys dirty = new DirtyKeys();
        final BooleanSupplier stopped;
        View view;
        long dbReads;
        long dirtyReads;
        long missing;
        long rejected;
        long retries;
        boolean closed;

        Adapter(View view, BooleanSupplier stopped) {
            this.view = view;
            this.stopped = stopped;
        }

        @Override public void move(View next) { view = next; }
        @Override public long dbReads() { return dbReads; }
        @Override public long dirtyReads() { return dirtyReads; }
        @Override public long missing() { return missing; }
        @Override public long rejected() { return rejected; }
        @Override public long retries() { return retries; }
        @Override public long droppedNotifications() { return dirty.dropped(); }
    }

    /** Bind optional declarations once. The hot paths invoke descriptor-adapted, typed handles. */
    final class Access {
        private Access() {}

        static Class<?> type(String name) throws ClassNotFoundException {
            return Class.forName(name, false, ExternalLodProvider.class.getClassLoader());
        }

        static MethodHandle method(Class<?> owner, String name, Class<?> returnType, Class<?>[] nativeParams,
                                   Class<?>... adaptedParams) throws ReflectiveOperationException {
            return MethodHandles.publicLookup().unreflect(owner.getMethod(name, nativeParams))
                    .asType(MethodType.methodType(returnType, adaptedParams));
        }

        static MethodHandle virtual(Class<?> owner, String name, Class<?> returnType) throws ReflectiveOperationException {
            return method(owner, name, returnType, new Class<?>[0], Object.class);
        }

        static MethodHandle field(Class<?> owner, String name, Class<?> returnType, Class<?>... receiver)
                throws ReflectiveOperationException {
            Field field = owner.getDeclaredField(name);
            if (!field.trySetAccessible()) throw new IllegalAccessException(field.toString());
            return MethodHandles.lookup().unreflectGetter(field).asType(MethodType.methodType(returnType, receiver));
        }
    }
}
