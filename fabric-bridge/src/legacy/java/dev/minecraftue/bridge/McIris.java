package dev.minecraftue.bridge;

import net.fabricmc.loader.api.FabricLoader;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;

/** Iris 1.8.8 runs in both named and intermediary namespaces. Never load Minecraft classes during Mixin selection. */
public final class McIris {
    static final String VERSION = "1.8.8";
    private static final String ENTRY = "net.minecraft.class_350$class_351";

    private McIris() {}

    private static String descriptor(String intermediary) {
        String mapped = FabricLoader.getInstance().getMappingResolver().mapClassName("intermediary", intermediary);
        return "L" + mapped.replace('.', '/') + ";";
    }

    public static String toggleSelector() {
        return "toggleShaders(" + descriptor("net.minecraft.class_310") + "Z)V";
    }

    public static String addEntrySelector() {
        String name = FabricLoader.getInstance().getMappingResolver().mapMethodName("intermediary",
                "net.minecraft.class_350", "method_25321", "(Lnet/minecraft/class_350$class_351;)I");
        return name + "(" + descriptor(ENTRY) + ")I";
    }

    public static String addPackDescriptor(String owner) { return "(ILjava/lang/String;)V"; }

    public static boolean insertionPoint(MethodNode refresh, int topRow, int addPack) {
        // The first emptiness check runs after the header and before the optional pinned download button.
        for (int i = 0; i < refresh.instructions.size(); i++) {
            if (refresh.instructions.get(i) instanceof MethodInsnNode call && call.getOpcode() == Opcodes.INVOKEINTERFACE
                    && call.owner.equals("java/util/List") && call.name.equals("isEmpty") && call.desc.equals("()Z")) {
                return topRow >= 0 && topRow < i && i < addPack;
            }
        }
        return false;
    }
}
