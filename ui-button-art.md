# Why SLRR's menus are labels on an empty page

The options menu draws its five items as text floating on the background with
nothing behind them. That was recorded here as a missing asset — `frontend.rpk`
entry `0x18 buttonX` names `frontend\textures\ButtonX.ptx` and no such file
ships. With the game's own Java source in hand that reading is wrong, and the
real answer is better.

## `buttonX` is the null-skin sentinel

`Osd.java`:

```java
final static ResourceRef RRT_NONE = new ResourceRef(frontend:0x00000018r);
    //atlatszo textura, mesh-t se renderelunk ha ezt kapja
final static ResourceRef RRT_TEST = RRT_NONE;
//final static ResourceRef RRT_TEST = new ResourceRef(frontend:0x00D8r);
```

The Hungarian comment reads *"transparent texture, we do not render the mesh
either if it gets this"*. `0x18` is the **sentinel for no background**, so its
file is supposed to be absent — nothing is lost from the install.

`RectangleTemplate` acts on it:

```java
public RectangleTemplate( float w, float h, ResourceRef texture )
{
    width = w; height = h;
    if( texture && texture != Osd.RRT_NONE )
    {
        dub.duplicate( defType );              // frontend:0x00D7
        dub.changeResource( defTexture, texture );
        newMsh.duplicate( defMesh );
        newMsh.scaleMesh( w, h, 1.0 );
        dub.changeResource( defMesh, newMsh );
    }
}
```

Handed `RRT_NONE` it builds **nothing at all**: `dub` stays an empty
`RenderRef`, and `Rectangle`'s `new RenderRef( r, rt.dub, "Rectangle" )`
therefore instantiates a node with no resource behind it. That is exactly what
the host's scene snapshot shows — six `Rectangle` nodes at `rid 0000:0000`,
one per button, with no substitutions on them. They are not a failure to
record an id. There is no id.

So **every stock button in SLRR's frontend is a label on nothing, by
decision.** The line that would give it a skin is sitting right there,
commented out.

## Uncommenting it is not enough either

`frontend:0x00D8` is `button1`, and it names `frontend\textures\Button1.ptx`,
which does ship. That file is a **4×4 fully transparent image** — RGB 0, alpha
0 everywhere. So the commented-out skin draws nothing either. The frontend
ships no button art at all.

Three sibling entries confirm the shape rather than contradict it:

```
0x18 buttonX   frontend\textures\ButtonX.ptx    absent  — the sentinel
0xd8 button1   frontend\textures\Button1.ptx    4x4 transparent
0x19 button1L  frontend\textures\Button1.ptx    the same file
0x1a button1R  frontend\textures\Button1.ptx    the same file
```

Real frontend art does ship, just not for buttons:

```
0x0028  bg_infoline     buttons\Info_holder.png    32x32  dark panel, gold rule
0x0024  bg_icons        buttons\Icon_holder.png    512x64 wide holder
0x012b  icon_highlite   buttons\hl.png             32x32  orange highlight
0x013c  icon_highlite   buttons\hld.png            32x32  red highlight
0x00cb  textboxbg       TextboxBg.dds              512x128 dark box
0x0133  headertile      FE_upper_stripe.dds        the header rule
```

## What the host does now

`--ui skin [hex id]` passes an arbitrary `frontend.rpk` texture entry where the
script passes `RRT_TEST`, which is the same thing as removing the comment and
choosing a skin. It defaults to `0x28`. With it the toolkit builds the
rectangles, the substitutions land, and the renderer draws seven panels instead
of one:

```
--ui              drew 7 labels and 1 panels     stock
--ui skin 0x28    drew 7 labels and 7 panels     Info_holder, a gold rule
--ui skin 0xcb    drew 7 labels and 7 panels     TextboxBg, a dark box
```

This is the SLRR 3.0 decision point, not a bug fix: the rework has to **supply
button art**, because the base game never did. The host can now show a
candidate in place before anyone draws one.

**Known, not yet chased:** the drawn rectangles sit about half a row off their
labels. `createButton` places the rectangle at `convertTextCoordinates(ax, y,
pri)` and then moves the label down by `Text.getFontSize(charset) /
(Config.video_y * vp.getHeight())` — "a font def fogoja a teteje, nekunk a
kozepe kell", *the font's anchor is its top, we want its centre*. The host
applies one of those two conversions differently from the other, and the
offset is the difference.

## The script resource id was already decoded

An older note here listed "the high half of a script resource id" as open. It
is not, and the host has read it correctly since the car-assembly work: a
`Const::Rid` is two u32s where the **first is an index into the module's own
CONS table** and what it points at is the `.rpk` path the id belongs to.

```
Text.class     a=0x006f b=0x0025   cons[0x6f] = "frontend.rpk"   RID_SLII24
Osd.class      a=0x0333 b=0x0018   cons[0x333] = "frontend.rpk"  RRT_NONE
Baiern.class   a=0x0093 b=0x0102   cons[0x93] = "cars\racers\Baiern.rpk"
```

So a script-side reference names its pack outright. The 255 distinct "high
halves" fitted no function of (pack, kind) because they were never a selector —
they are constant-pool slots, and each class numbers its own pool. Two values
selecting "different collections of the same pack" were simply two pool entries
holding the same string in different classes. `openslrr` reads the same tag as
"CONS Resource (pack utf8 + local id), not pool index", which is the same
conclusion from the other side.
