package dev.minecraftue.bridge;

import org.objectweb.asm.tree.MethodNode;

/** Shader-list anchors in the unobfuscated renderer. */
public final class McIris {
    static final String VERSION = "1.11.4";

    private McIris() {}

    public static String toggleSelector() { return "toggleShaders(Lnet/minecraft/client/Minecraft;Z)V"; }

    public static String addEntrySelector() {
        return "addEntry(Lnet/minecraft/client/gui/components/AbstractSelectionList$Entry;)I";
    }

    public static String addPackDescriptor(String owner) {
        return "(ILjava/lang/String;)L" + owner + "$ShaderPackEntry;";
    }

    public static boolean insertionPoint(MethodNode refresh, int topRow, int addPack) {
        return topRow >= 0 && addPack > topRow;
    }
}
