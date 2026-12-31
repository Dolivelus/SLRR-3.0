package java.game;

import java.util.resource.GameRef;

class Trigger
{
    static final int DEFAULT = system:0x00000034r;
    GameRef trigger;
    Navigator nav;
    Marker marker;

    public Trigger(GameRef p1, GameRef p2, Vector3 p3, String p4)
    {
        this(p1, p2, p3, 20.0, p4);
    }

    public Trigger(GameRef p1, GameRef p2, Vector3 p3, float p4, String p5)
    {
        if (p2 == null) {
            p2 = new GameRef(DEFAULT);
        }
        trigger = new GameRef(p1, p2.id(), p3.toString() + ",0,0,0,sphere," + p4, p5);
    }

    public Trigger(GameRef p1, GameRef p2, Vector3 p3, float p4, float p5, float p6, String p7)
    {
        if (p2 == null) {
            p2 = new GameRef(DEFAULT);
        }
        trigger = new GameRef(p1, p2.id(), p3.toString() + ",0,0,0,box," + p4 + "," + p5 + "," + p6, p7);
    }

    // SLRR 3.0: an oriented box, as the Steam 2.3.1 scripts have it. Add-on maps made for 2.3.1
    // (Laguna Seca) build their start and sector triggers with it; without it the engine got a
    // null trigger and crashed in addNotification.
    public Trigger(GameRef p1, GameRef p2, Vector3 p3, Ypr p4, float p5, float p6, float p7, String p8)
    {
        if (p2 == null) {
            p2 = new GameRef(DEFAULT);
        }
        String o = ",0,0,0,box,";
        if (p4) {
            o = "," + p4.y + "," + p4.p + "," + p4.r + ",box,";
        }
        trigger = new GameRef(p1, p2.id(), p3.toString() + o + p5 + "," + p6 + "," + p7, p8);
    }

    public void finalize()
    {
        if (trigger) {
            trigger.destroy();
            trigger = null;
        }
        if (nav) {
            nav.remMarker(marker);
        }
    }
}

