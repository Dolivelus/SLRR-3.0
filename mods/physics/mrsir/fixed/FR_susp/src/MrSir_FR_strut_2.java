package java.game.parts.running_gear.fr_susp;

import java.render.osd.*;
import java.io.*;
import java.util.*;
import java.util.resource.*;
import java.game.*;
import java.game.cars.*;
import java.game.parts.*;
import java.game.parts.bodypart.*;
import java.game.parts.enginepart.*;
import java.game.parts.rgearpart.*;

public class MrSir_FR_strut_2 extends Suspension{

float default_camber, default_toe, default_spacer;
float old_camber = 0.0;
float max_camber = 4.5;
float min_camber = -4.5;
float old_toe = 0.0;
float max_toe = 2.0;
float min_toe = -2.0;
float old_spacer = 0.0;
float spacer = 0.0;
float max_spacer = 0.2;
float min_spacer = 0.0;

// SLRR 3.0 physics: caster, for the engine tyre work (not sent as wheel pitch)
float caster_angle = 5.0;
float default_caster = 5.0;
float old_caster = 0.0;
float max_caster = 10.0;
float min_caster = 0.0;

public MrSir_FR_strut_2( int id ){
super( id );

name = "MrSir Front Right Adjustable Strut 2";

value = tHUF2USD(50.0);
brand_new_prestige_value = 30.0;

VICx = 2.446;
VICy = -0.125;

LICy = -0.13;
LICz = 0.8;

default_camber = 0.0;
default_toe = 0.0;
default_spacer = 0.0;

camber = 0.0;
toe = 0.0;
spacer = 0.0;
side = SD_RIGHT;
}

public void updatevariables(){
if (!the_car)
getCar_LocalVersion();
if (the_car){
int i = getWheelID();
WheelRef whl = the_car.getWheel(i);
if (whl){
whl.setArm(0.296, -0.294, 0.03, 0.0, 0.0, 0.0, 1.0);
whl.setHub(0.0, 0.077+side*spacer, -0.043, -0.004, -0.071+side*camber*DEG2RAD, 0.407, 0.0-side*toe*DEG2RAD, -0.071, 0.407, 0.0);
the_car.setSlotPos(101+i, new Vector3(0.124, 0, 0), null);
the_car.setSlotPos(111+i, new Vector3(0.113, 0, 0), null);
setRollCenter(whl);
setSuspensionGeometry(whl);
pmMailbox();

}}
}

public void load( File saveGame ){
super.load( saveGame );

int save_ver = saveGame.readInt();

if (save_ver >= 1){

camber = saveGame.readFloat();
toe = saveGame.readFloat();
spacer = saveGame.readFloat();
}
if (save_ver >= 3)
caster_angle = saveGame.readFloat();
}

public void save( File saveGame ){
super.save( saveGame );

int save_ver = 3;

saveGame.write( save_ver );
if (save_ver >= 1){

saveGame.write( camber );
saveGame.write( toe );
saveGame.write( spacer );
}
if (save_ver >= 3)
saveGame.write( caster_angle );
}

// SLRR 3.0 physics: caster for the SLRR 3.0 engine host, in a 16-entry ring at 0x62A900
// (memory the game never uses; a game without the host writes there and nothing reads it)
public void pmMailbox(){
int i = RawEdit.getI( 0x62A908 );
i = i - (i/16)*16;
if (i < 0)
i = 0;
int a = 0x62A910 + i*16;
RawEdit.setF( a+4, side*camber*DEG2RAD );
RawEdit.setF( a+8, caster_angle );
RawEdit.setF( a, side*VICx );
RawEdit.setI( 0x62A908, i+1 );
}

public float getCasterDeg(){
return caster_angle;
}

public int isTuneable(){
return 1;
}

public void buildTuningMenu( Menu m ){
old_camber = camber;
old_toe = toe;
old_spacer = spacer;
old_caster = caster_angle;
m.addItem( "Camber", 1, camber, min_camber, max_camber, (max_camber-min_camber)/0.5+1, null ).printValue("   %1.1f Degrees");
m.addItem( "Toe", 2, toe, min_toe, max_toe, (max_toe-min_toe)/0.1+1, null ).printValue("   %1.1f Degrees");
m.addItem( "Spacer", 3, spacer, min_spacer, max_spacer, (max_spacer-min_spacer)/0.0001+1, null ).printValue("   %1.4f m");
m.addItem( "Caster", 4, caster_angle, min_caster, max_caster, (max_caster-min_caster)/0.5+1, null ).printValue("   %1.1f Degrees");
m.addItem( "Reset to factory defaults", 0 );
GameLogic.player.car.wakeUp();
}

public void endTuningSession( int cancelled ){
if( cancelled ){
camber = old_camber;
toe = old_toe;
spacer = old_spacer;
caster_angle = old_caster;
}else{
if (camber != old_camber)
GameLogic.spendTime(5*60);
if (toe != old_toe)
GameLogic.spendTime(5*60);
if (spacer != old_spacer)
GameLogic.spendTime(5*60);
if (caster_angle != old_caster)
GameLogic.spendTime(5*60);
getCar_LocalVersion();
if (the_car)
the_car.forceUpdate();
}
}

public void handleMessage( Event m ){
if( m.cmd == 0 ){
camber = default_camber;
toe = default_toe;
spacer = default_spacer;
caster_angle = default_caster;
m.gadget.osd.findGadget( this, 1 ).setValue( camber );
m.gadget.osd.findGadget( this, 2 ).setValue( toe );
m.gadget.osd.findGadget( this, 3 ).setValue( spacer );
m.gadget.osd.findGadget( this, 4 ).setValue( caster_angle );
}else if( m.cmd == 1 ){
camber = ((Slider)m.gadget).value;
}else if( m.cmd == 2 ){
toe = ((Slider)m.gadget).value;
}else if( m.cmd == 3 ){
spacer = ((Slider)m.gadget).value;
}else if( m.cmd == 4 ){
caster_angle = ((Slider)m.gadget).value;
}
}
}
