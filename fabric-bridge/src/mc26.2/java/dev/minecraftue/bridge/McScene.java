package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import dev.minecraftue.bridge.mixin.GameRendererAccessor;
import dev.minecraftue.bridge.mixin.ScreenEffectRendererAccessor;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.texture.TextureManager;
import net.minecraft.client.resources.model.ModelBakery;
import net.minecraft.resources.Identifier;
import net.minecraft.world.level.block.entity.SignBlockEntity;
import net.minecraft.world.level.block.entity.SignText;
import net.minecraft.world.level.block.state.BlockState;

import java.util.List;

final class McScene {
    private McScene() {}
    static final List<Identifier> CRACK_TEXTURES = ModelBakery.BREAKING_LOCATIONS;
    static Identifier intentionalMissing() { return TextureManager.INTENTIONAL_MISSING_TEXTURE; }
    static int skyRgb(int color) { return color & 0xffffff; }
    static SignText front(SignBlockEntity sign) { return sign.getFrontText(); }
    static SignText back(SignBlockEntity sign) { return sign.getBackText(); }
    static float swing(LocalPlayer player) { return player.getAttackAnim(1.0f); }
    static BlockState blocking(LocalPlayer player, Camera camera) {
        return ScreenEffectRendererAccessor.minecraftUe$getViewBlockingState(player);
    }

    private static GameRendererAccessor access(GameRenderer renderer) { return (GameRendererAccessor) renderer; }
    private static ScreenEffectRendererAccessor effects(GameRenderer renderer) {
        return (ScreenEffectRendererAccessor) access(renderer).minecraftUe$getScreenEffectRenderer();
    }
    static boolean effectActive(GameRenderer renderer) { return access(renderer).minecraftUe$effectActive(); }
    static Identifier postEffect(GameRenderer renderer) { return access(renderer).minecraftUe$postEffect(); }
    static float spinningAngle(GameRenderer renderer, float tick) {
        return access(renderer).minecraftUe$spinningTime() + tick * access(renderer).minecraftUe$spinningSpeed();
    }
    static boolean activating(GameRenderer renderer) {
        var effects = effects(renderer);
        return effects.minecraftUe$getItemActivationTicks() > 0 && effects.minecraftUe$getItemActivationItem() != null;
    }
    static void submitHands(Minecraft client, float tick, PoseStack pose, SubmitNodeCollector submits) {
        var entities = client.getEntityRenderDispatcher();
        entities.getItemInHandRenderer().submitHandsWithItems(tick, pose, submits, client.player,
                entities.getPackedLightCoords(client.player, tick));
    }
    static void submitActivation(GameRenderer renderer, float tick, SubmitNodeCollector submits) {
        effects(renderer).minecraftUe$renderItemActivationAnimation(new PoseStack(), tick, submits);
    }
}
