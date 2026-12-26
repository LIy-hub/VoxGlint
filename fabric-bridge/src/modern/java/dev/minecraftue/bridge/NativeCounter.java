package dev.minecraftue.bridge;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;

final class NativeCounter {
    private static final SymbolLookup KERNEL = SymbolLookup.libraryLookup("kernel32.dll", Arena.global());
    private static final ThreadLocal<MemorySegment> OUT = ThreadLocal.withInitial(
            () -> Arena.ofAuto().allocate(ValueLayout.JAVA_LONG));
    private static final MethodHandle COUNTER = query("QueryPerformanceCounter");
    static final long FREQUENCY = read(query("QueryPerformanceFrequency"));

    private static MethodHandle query(String name) {
        return Linker.nativeLinker().downcallHandle(KERNEL.find(name).orElseThrow(),
                FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
    }

    static long now() { return read(COUNTER); }

    private static long read(MethodHandle query) {
        MemorySegment result = OUT.get();
        try {
            if ((int) query.invokeExact(result) == 0) throw new IllegalStateException("Windows counter unavailable");
            return result.get(ValueLayout.JAVA_LONG, 0);
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("Windows counter read failed", failure);
        }
    }
}
