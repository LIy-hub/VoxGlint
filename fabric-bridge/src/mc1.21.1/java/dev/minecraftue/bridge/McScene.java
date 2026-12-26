package dev.minecraftue.bridge;

import dev.minecraftue.bridge.mixin.GameRendererAccessor;
import dev.minecraftue.bridge.mixin.ScreenEffectRendererAccessor;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.resources.model.ModelBakery;
import net.minecraft.resources.ResourceLocation;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.level.block.entity.SignBlockEntity;
import net.minecraft.world.level.block.entity.SignText;
import net.minecraft.world.level.block.state.BlockState;

import java.util.List;

final class McScene {
    private McScene() {}
    static final List<ResourceLocation> CRACK_TEXTURES = ModelBakery.BREAKING_LOCATIONS;
    static SignText front(SignBlockEntity sign) { return sign.getFrontText(); }
    static SignText back(SignBlockEntity sign) { return sign.getBackText(); }
    static float swing(LocalPlayer player) { return player.getAttackAnim(1); }
    static BlockState blocking(LocalPlayer player, Camera camera) {
        return ScreenEffectRendererAccessor.minecraftUe$blocking(player);
    }
    static boolean effectActive(GameRenderer renderer) {
        return ((GameRendererAccessor) renderer).minecraftUe$effectActive();
    }
    static ResourceLocation postEffect(GameRenderer renderer) {
        var effect = renderer.currentEffect();
        if (effect == null) return null;
        var id = McResources.parse(effect.getName());
        String path = id.getPath();
        return path.startsWith("shaders/post/") && path.endsWith(".json")
                ? id.withPath(path.substring(13, path.length() - 5)) : id;
    }
    static float spinningAngle(GameRenderer renderer, float tick) {
        var player = Minecraft.getInstance().player;
        int speed = player != null && player.hasEffect(MobEffects.CONFUSION) ? 7 : 20;
        return (((GameRendererAccessor) renderer).minecraftUe$animationTick() + tick) * speed;
    }
    static boolean activating(GameRenderer renderer) {
        var access = (GameRendererAccessor) renderer;
        return access.minecraftUe$activationTicks() > 0 && access.minecraftUe$activationItem() != null;
    }
}
