package dev.minecraftue.bridge;
import java.util.Random;

/** Differential comparison to WorldBridge's original basis/advertisement scalar state. */
public final class SceneCaptureHistoryContract {
    private record Model(int id) {}
    private record Atlas(int id) {}
    private record Environment(int id) {}
    private static int assertions;
    private static void check(boolean ok,String message) {
        assertions++;
        if (!ok) throw new AssertionError(message);
    }

    public static void main(String[] args) {
        var actual=new SceneCaptureHistory<Model,Atlas,Environment>();
        var models=new Model[]{null,new Model(1),new Model(1),new Model(2)};
        var atlases=new Atlas[]{null,new Atlas(1),new Atlas(1),new Atlas(2)};
        var environments=new Environment[]{new Environment(1),new Environment(1),new Environment(2)};
        Model model=null;Atlas atlas=null;SceneCaptureHistory.MeshOptions options=null;
        boolean sample=false, extended=false;
        Environment advertised=null;
        Random rand=new Random(20261228);
        for(int i=0;i<20_000;i++) {
            Model m=models[rand.nextInt(models.length)];Atlas a=atlases[rand.nextInt(atlases.length)];
            var o=new SceneCaptureHistory.MeshOptions(rand.nextBoolean(),rand.nextBoolean(),rand.nextInt(3),
                    rand.nextBoolean(),rand.nextBoolean());
            Environment e=environments[rand.nextInt(environments.length)];boolean ext=rand.nextBoolean();
            check(actual.basisChanged(m,a,o)==(m!=model || a!=atlas || !o.equals(options)),
                    "basis compare by model and atlas identity, options value");
            check(actual.environmentChanged(e,ext)==(!e.equals(advertised)||ext!=extended),"environment/extended dedup");
            switch(rand.nextInt(5)) {
                case 0 -> {actual.selectBasis(m,a,o);model=m;atlas=a;options=o;}
                case 1 -> {actual.resetEnvironment();sample=false;advertised=null;extended=false;}
                case 2 -> {actual.requestEnvironmentSample();sample=true;}
                case 3 -> {actual.consumeEnvironmentSample();sample=false;}
                case 4 -> {actual.environmentSent(e,ext);advertised=e;extended=ext;}
            }
            check(actual.modelSource()==model && actual.environmentSamplePending()==sample,"active basis/sample facts");
        }
        var opt=new SceneCaptureHistory.MeshOptions(true,true,2,false,false);
        actual.selectBasis(models[1],atlases[1],opt);
        check(actual.basisChanged(models[2],atlases[1],opt),"equal-but-different model identity changes");
        check(actual.basisChanged(models[1],atlases[2],opt),"equal-but-different atlas identity changes");
        check(!actual.basisChanged(models[1],atlases[1],new SceneCaptureHistory.MeshOptions(true,true,2,false,false)),"equal options stable");
        actual.requestEnvironmentSample();actual.resetEnvironment();
        check(actual.modelSource()==models[1] && !actual.environmentSamplePending(),"scene env reset preserves basis");
        actual.environmentSent(environments[0],true);
        check(!actual.environmentChanged(environments[1],true) && actual.environmentChanged(environments[1],false),"equal env and changed capability");
        System.out.println("SceneCaptureHistoryContract PASS: "+assertions+" assertions");
    }
}
