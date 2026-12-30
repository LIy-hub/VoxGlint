package dev.minecraftue.bridge;

import java.util.Random;

public final class ConnectionBindingContract {
    private record Peer(int id, boolean viewport, Control shm) {}
    private record Transport(int id, Peer current) {}
    private record Control(int id, boolean outline) {}
    private static int assertions;
    private static void check(boolean ok,String message) {
        assertions++;
        if (!ok) throw new AssertionError(message);
    }
    public static void main(String[] args) {
        var actual = new ConnectionBinding<Transport,Peer,Control>();
        var controls = new Control[]{null,new Control(1,true),new Control(2,false)};
        var peers = new Peer[]{null,new Peer(1,true,controls[1]),new Peer(1,true,controls[1]),
                new Peer(2,false,controls[2]),new Peer(3,true,null)};
        var transports = new Transport[]{null,new Transport(1,peers[1]),new Transport(1,peers[2]),
                new Transport(2,peers[3]),new Transport(3,peers[4])};
        Transport transport=null;
        Peer peer=null; Control control=null; boolean outline=false;
        Random random=new Random(20261228);
        for(int i=0;i<20_000;i++) {
            var p=peers[random.nextInt(peers.length)];
            switch(random.nextInt(4)) {
                case 0 -> {transport=transports[random.nextInt(transports.length)]; actual.setTransport(transport);}
                case 1 -> {peer=p;actual.adoptPeer(peer);}
                case 2 -> {control=null;actual.clearControl();}
                case 3 -> {control=p==null?null:p.shm(); outline=control!=null && control.outline();
                    actual.bindControl(p,Peer::shm,Control::outline);}
            }
            check(actual.transport()==transport && actual.peer()==peer && actual.control()==control &&
                    actual.selectionOutlineSupported()==outline,"exact phased binding state");
            var expected=peer!=null && transport!=null && peer.viewport() && transport.current()==peer?peer:null;
            int[] calls={0,0};
            check(actual.presentationPeer(x->{calls[0]++;return x.viewport();},t->{calls[1]++;return t.current();})==expected,
                    "presentation identity, nonzero viewport and current transport");
            check(calls[0]==(peer!=null && transport!=null?1:0),"viewport read only after null checks");
            check(calls[1]==(peer!=null && transport!=null && peer.viewport()?1:0),"current read only after viewport");
        }
        actual.setTransport(transports[1]); actual.adoptPeer(peers[1]); actual.bindControl(peers[1],Peer::shm,Control::outline);
        actual.adoptPeer(peers[2]);
        check(actual.control()==controls[1] && actual.presentationPeer(Peer::viewport,Transport::current)==null,
                "equal stale peer rejected by identity; old control remains until explicit bind");
        actual.clearControl();
        check(actual.selectionOutlineSupported(),"original end-session leaves capability flag until next bind");
        actual.bindControl(null,Peer::shm,Control::outline);
        check(!actual.selectionOutlineSupported(),"null binding clears capability flag");
        System.out.println("ConnectionBindingContract PASS: "+assertions+" assertions");
    }
}
