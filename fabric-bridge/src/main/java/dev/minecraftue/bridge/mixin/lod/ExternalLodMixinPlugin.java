package dev.minecraftue.bridge.mixin.lod;

import dev.minecraftue.bridge.ExternalLodHooks;
import org.objectweb.asm.tree.ClassNode;
import org.spongepowered.asm.mixin.extensibility.IMixinConfigPlugin;
import org.spongepowered.asm.mixin.extensibility.IMixinInfo;

import java.util.List;
import java.util.Set;

public final class ExternalLodMixinPlugin implements IMixinConfigPlugin {
    private static String simpleName(String mixinName) {
        return mixinName.substring(mixinName.lastIndexOf('.') + 1);
    }

    @Override public void onLoad(String mixinPackage) {}
    @Override public String getRefMapperConfig() { return null; }
    @Override public List<String> getMixins() { return null; }
    @Override public void acceptTargets(Set<String> targets, Set<String> otherTargets) {}
    @Override public void preApply(String target, ClassNode node, String mixin, IMixinInfo info) {}
    @Override public boolean shouldApplyMixin(String target, String mixin) {
        return ExternalLodHooks.enabledMixin(simpleName(mixin));
    }
    @Override public void postApply(String target, ClassNode node, String mixin, IMixinInfo info) {
        ExternalLodHooks.appliedMixin(simpleName(mixin));
    }
}
