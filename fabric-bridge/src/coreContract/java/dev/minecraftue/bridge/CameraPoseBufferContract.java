package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.Random;

public final class CameraPoseBufferContract {
    private static int assertions;
    private static void check(boolean ok, String reason) {
        assertions++;
        if(!ok) throw new AssertionError(reason);
    }

    public static void main(String[] args) {
        var actual=new CameraPoseBuffer(104,96);
        // Literal independent protocol slot offsets; payload occupies 94 sequential bytes,
        // viewport at 96, original zero-filled gap/trailing reserved bytes.
        actual.begin(0x12345678);
        actual.position(1,-2,3);
        actual.forward(4,5,6);
        actual.up(7,8,9);
        actual.projection(70,1.5f);
        actual.appliedLookSerial(0x11223344);
        actual.playerView(2,10,11,12);
        actual.appliedLookCapture(0x55667788);
        ByteBuffer slot=actual.finish(3,0x10203040);
        check(slot.capacity()==104 && slot.position()==94 && slot.limit()==104,"slot size/write position");
        check(slot.getInt(0)==0x12345678,"scene offset");
        check(slot.getDouble(4)==1 && slot.getDouble(12)==-2 && slot.getDouble(20)==3,"position offsets");
        check(slot.getFloat(28)==4 && slot.getFloat(32)==5 && slot.getFloat(36)==6,"forward offsets");
        check(slot.getFloat(40)==7 && slot.getFloat(44)==8 && slot.getFloat(48)==9,"up offsets");
        check(slot.getFloat(52)==70 && slot.getFloat(56)==1.5f,"projection offsets");
        check(slot.getInt(60)==0x11223344 && slot.get(64)==2,"look serial/view offsets");
        check(slot.getDouble(65)==10 && slot.getDouble(73)==11 && slot.getDouble(81)==12,"player position offsets");
        check(slot.getInt(89)==0x55667788 && slot.get(93)==3,"capture serial/movement offsets");
        check(slot.getShort(94)==0 && slot.getInt(96)==0x10203040 && slot.getInt(100)==0,"reserved bytes and viewport");
        byte[] original=slot.array();
        Random rng=new Random(20261228L);
        ByteBuffer oracle=ByteBuffer.allocate(104);
        for(int i=0;i<20_000;i++) {
            int scene=rng.nextInt(), serial=rng.nextInt(), capture=rng.nextInt(), gen=rng.nextInt();
            double x=rng.nextDouble(),y=rng.nextDouble(),z=rng.nextDouble();
            float fx=rng.nextFloat(),fy=rng.nextFloat(),fz=rng.nextFloat(),ux=rng.nextFloat(),uy=rng.nextFloat(),uz=rng.nextFloat();
            float fov=rng.nextFloat()*179f, aspect=rng.nextFloat()*3f;
            int player=rng.nextInt(3), movement=rng.nextInt(4);
            double px=rng.nextDouble(),py=rng.nextDouble(),pz=rng.nextDouble();
            actual.begin(scene);actual.position(x,y,z);actual.forward(fx,fy,fz);actual.up(ux,uy,uz);
            actual.projection(fov,aspect);actual.appliedLookSerial(serial);actual.playerView(player,px,py,pz);actual.appliedLookCapture(capture);
            slot=actual.finish(movement,gen);
            oracle.clear().putInt(scene).putDouble(x).putDouble(y).putDouble(z);
            oracle.putFloat(fx).putFloat(fy).putFloat(fz).putFloat(ux).putFloat(uy).putFloat(uz);
            oracle.putFloat(fov).putFloat(aspect).putInt(serial).put((byte)player).putDouble(px).putDouble(py).putDouble(pz);
            oracle.putInt(capture).put((byte)movement).putInt(96,gen);
            check(slot.array()==original,"single reusable buffer");
            check(slot.position()==oracle.position() && Arrays.equals(slot.array(),oracle.array()),"all 104 bytes baseline parity");
        }
        float[] values={Float.NaN,Float.NEGATIVE_INFINITY,Float.POSITIVE_INFINITY,-1f,-0f,0f,.1f,Math.nextUp(.1f),178.9f,179f,180f,1.6f};
        for(float fov:values)for(float aspect:values)
            check(CameraPoseBuffer.validProjection(fov,aspect)==(!( !(fov>.1f&&fov<179f) || !Float.isFinite(aspect) || aspect<=0)),"projection exact validity");
        for(int generation:new int[]{0,1,-1})for(int width:new int[]{0,800,1920})for(int height:new int[]{0,600,1080})for(float aspect:values) {
            int expected=generation;
            if(expected!=0){float framebuffer=(float)width/height;if(!(Math.abs(aspect-framebuffer)<=framebuffer*.0001f))expected=0;}
            check(CameraPoseBuffer.checkViewportAspect(generation,width,height,aspect)==expected,"viewport aspect exact baseline");
        }
        System.out.println("CameraPoseBufferContract PASS: "+assertions+" assertions");
    }
}
