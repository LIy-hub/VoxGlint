package example.voxglint.fixture;

import net.fabricmc.api.ModInitializer;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.resources.Identifier;
import net.minecraft.resources.ResourceKey;
import net.minecraft.util.StringRepresentable;
import net.minecraft.world.InteractionResult;
import net.minecraft.world.entity.player.Player;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.block.entity.BlockEntityType;
import net.minecraft.world.level.block.state.BlockBehaviour;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.StateDefinition;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import net.minecraft.world.level.block.state.properties.EnumProperty;
import net.minecraft.world.phys.BlockHitResult;

import java.util.Set;

/** A placeable test block. Its state syncs normally over Minecraft and survives save/reload. */
public final class LampMachineFixture implements ModInitializer {
    static final String TYPE = "voxglint_fixture:machine";
    static final EnumProperty<Mode> MODE = EnumProperty.create("fixture", Mode.class);
    private static BlockEntityType<MachineEntity> machineType;

    @Override
    public void onInitialize() {
        Identifier id = java.util.Objects.requireNonNull(Identifier.tryParse(TYPE));
        var key = ResourceKey.create(Registries.BLOCK, id);
        Block block = Registry.register(BuiltInRegistries.BLOCK, key,
                new MachineBlock(FixtureTypes.properties(key).strength(1.5f).noOcclusion()));
        machineType = Registry.register(BuiltInRegistries.BLOCK_ENTITY_TYPE, id,
                FixtureTypes.machine(block));
    }

    enum Mode implements StringRepresentable {
        NORMAL("normal"), HIDE("hide"), MISSING_TEXTURE("missing_texture"), CALLBACK_EXCEPTION("callback_exception");

        private final String value;
        Mode(String value) { this.value = value; }
        @Override public String getSerializedName() { return value; }
    }

    static final class MachineBlock extends FixtureBlock {
        MachineBlock(Properties properties) {
            super(properties);
            registerDefaultState(stateDefinition.any().setValue(BlockStateProperties.LIT, false).setValue(MODE, Mode.NORMAL));
        }

        @Override
        protected void createBlockStateDefinition(StateDefinition.Builder<Block, BlockState> builder) {
            builder.add(BlockStateProperties.LIT, MODE);
        }

        @Override public BlockEntity newBlockEntity(BlockPos position, BlockState state) {
            return new MachineEntity(position, state);
        }

        @Override
        protected InteractionResult useWithoutItem(BlockState state, Level level, BlockPos pos, Player player, BlockHitResult hit) {
            if (!level.isClientSide()) level.setBlockAndUpdate(pos, state.cycle(BlockStateProperties.LIT));
            return InteractionResult.SUCCESS;
        }
    }

    static final class MachineEntity extends BlockEntity {
        MachineEntity(BlockPos position, BlockState state) { super(machineType, position, state); }
        boolean running() { return getBlockState().getValue(BlockStateProperties.LIT); }
        Mode mode() { return getBlockState().getValue(MODE); }
        double gameTime() { return getLevel().getGameTime(); }
    }
}
