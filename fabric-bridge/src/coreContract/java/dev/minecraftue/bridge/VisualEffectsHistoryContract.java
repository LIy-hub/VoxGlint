package dev.minecraftue.bridge;

import java.util.Random;

/** Differential comparison of the real VFX history to the original host scalar state. */
public final class VisualEffectsHistoryContract {
    private record Entity(int id) {}
    private static int assertions;
    private static void check(boolean ok,String message) {
        assertions++;
        if (!ok) throw new AssertionError(message);
    }
    private static boolean same(float a,float b) { return Float.floatToRawIntBits(a)==Float.floatToRawIntBits(b); }
    private static float clamp(float x) {return Math.max(0f,Math.min(10f,x));}
    public static void main(String[] args) {
        var actual=new VisualEffectsHistory<Entity>();
        boolean has=false;
        int tag=0, epoch=0, viewport=0;
        float blur=0;
        Entity last=null;
        var entities=new Entity[]{null,new Entity(1),new Entity(1),new Entity(2)};
        float[] edges={Float.NaN,Float.POSITIVE_INFINITY,Float.NEGATIVE_INFINITY,-0.0f,0.0f,-2f,11f,9f,5.0f,-5.0f,5.00001f};
        var rng=new Random(20261228L);
        for(int i=0;i<30_000;i++){
            float v=rng.nextBoolean()?edges[rng.nextInt(edges.length)]:rng.nextFloat()*20f-10f;
            switch(rng.nextInt(8)){
                case 0 -> {actual.resetScene();viewport=0;blur=0;has=false;last=null;}
                case 1 -> {actual.beginFrame();blur=0;}
                case 2 -> {actual.clearSnapshot();has=false;}
                case 3 -> {actual.acceptSnapshot();has=true;}
                case 4 -> {check(actual.nextFrameTag()==++tag,"frame tag");}
                case 5 -> {viewport=rng.nextInt();actual.setViewportGeneration(viewport);}
                case 6 -> {
                    Entity e=entities[rng.nextInt(entities.length)];actual.updateCameraEntity(e);
                    if(e!=last){last=e;epoch++;}
                }
                case 7 -> {
                    if(rng.nextBoolean()){blur=Float.isFinite(v)?BridgeMath.clamp(v,0f,10f):0f;check(same(actual.updateMenuBlur(v),blur),"republish blur normalization");}
                    else {if(v>=0) blur=v;check(same(actual.captureMenuBlur(v),BridgeMath.clamp(blur,0f,10f)),"sample blur fallback");}
                }
            }
            check(actual.hasSnapshot()==has && actual.cameraEntityEpoch()==epoch && actual.viewportGeneration()==viewport,"snapshot/epoch/viewport");
        }
        for(float yaw:edges)for(float pitch:edges)
            check(VisualEffectsHistory.invalidLookDelta(yaw,pitch)==(!Float.isFinite(yaw)||!Float.isFinite(pitch)
                    ||Math.abs(yaw)>5f||Math.abs(pitch)>5f),"look delta finite/threshold");
        actual.resetScene();check(actual.nextFrameTag()==tag+1 && actual.cameraEntityEpoch()==epoch,"reset preserves frame/entity counters");
        // Distinct equal-valued entities still allocate a new epoch.
        actual.updateCameraEntity(entities[1]);actual.updateCameraEntity(entities[2]);
        check(actual.cameraEntityEpoch()==epoch+2,"entity identity");
        System.out.println("VisualEffectsHistoryContract PASS: "+assertions+" assertions");
    }
}
