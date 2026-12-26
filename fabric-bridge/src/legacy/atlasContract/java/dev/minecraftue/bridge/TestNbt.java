package dev.minecraftue.bridge;

import net.minecraft.nbt.CompoundTag;
import net.minecraft.nbt.ListTag;

/** Read the actual region through each release's NBT API. A missing tag must fail the test. */
record TestNbt(CompoundTag value) {
    boolean contains(String name) { return value.contains(name); }
    int number(String name) { if (!contains(name)) throw new AssertionError(name); return value.getInt(name); }
    String string(String name) { return value.getString(name); }
    byte[] bytes(String name) { return value.getByteArray(name); }
    long[] longs(String name) { return value.getLongArray(name); }
    TestNbt compound(String name) { return new TestNbt(value.getCompound(name)); }
    Entries list(String name, int type) { return new Entries(value.getList(name, type)); }

    record Entries(ListTag value) {
        int size() { return value.size(); }
        TestNbt compound(int index) { return new TestNbt(value.getCompound(index)); }
        String string(int index) { return value.getString(index); }
    }
}
