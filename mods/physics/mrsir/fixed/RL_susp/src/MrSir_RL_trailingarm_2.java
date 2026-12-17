package java.game.parts.running_gear.rl_susp;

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

public class MrSir_RL_trailingarm_2 extends Suspension{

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

public MrSir_RL_trailingarm_2( int id ){
super( id );

name = "MrSir Rear Left Trailing-arm 2";

value = tHUF2USD(50.0);
brand_new_prestige_value = 30.0;

VICx = 15.18;
VICy = -0.16;

LICy = -0.15;
LICz = -0.65;

default_camber = 0.0;
default_toe = 0.0;
default_spacer = 0.0;

camber = 0.0;
toe = 0.0;
spacer = 0.0;
side = SD_LEFT;
}

public void updatevariables(){
if (!the_car)
getCar_LocalVersion();
if (the_car){
int i = getWheelID();
WheelRef whl = the_car.getWheel(i);
if (whl){
whl.setArm(0.42, 0.352, 0.24-0.058, -0.176, 0.904, 0.0, 1.077);
whl.setHub(-1.0, 0.121, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
the_car.setSlotPos(101+i, new Vector3(-0.024-side*spacer, 0, 0), null);
the_car.setSlotPos(111+i, new Vector3(-0.013-side*spacer, 0, 0), null);
the_car.setSlotPos(121+i, new Vector3(-1*(side*spacer), 0, 0), null);
the_car.setSlotPos(301+i, new Vector3(-1*(side*spacer), 0, 0), null);
the_car.setSlotPos(311+i, new Vector3(-1*(side*spacer), 0, 0), null);
setRollCenter(whl);
setSuspensionGeometry(whl);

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
}

public void save( File saveGame ){
super.save( saveGame );

int save_ver = 2;

saveGame.write( save_ver );
if (save_ver >= 1){

saveGame.write( camber );
saveGame.write( toe );
saveGame.write( spacer );
}
}

public int isTuneable(){
return 1;
}

public void buildTuningMenu( Menu m ){
old_camber = camber;
old_toe = toe;
old_spacer = spacer;
m.addItem( "Camber", 1, camber, min_camber, max_camber, (max_camber-min_camber)/0.5+1, null ).printValue("   %1.1f Degrees");
m.addItem( "Toe", 2, toe, min_toe, max_toe, (max_toe-min_toe)/0.1+1, null ).printValue("   %1.1f Degrees");
m.addItem( "Spacer", 3, spacer, min_spacer, max_spacer, (max_spacer-min_spacer)/0.0001+1, null ).printValue("   %1.4f m");
m.addItem( "Reset to factory defaults", 0 );
GameLogic.player.car.wakeUp();
}

public void endTuningSession( int cancelled ){
if( cancelled ){
camber = old_camber;
toe = old_toe;
spacer = old_spacer;
}else{
if (camber != old_camber)
GameLogic.spendTime(5*60);
if (toe != old_toe)
GameLogic.spendTime(5*60);
if (spacer != old_spacer)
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
m.gadget.osd.findGadget( this, 1 ).setValue( camber );
m.gadget.osd.findGadget( this, 2 ).setValue( toe );
m.gadget.osd.findGadget( this, 3 ).setValue( spacer );
}else if( m.cmd == 1 ){
camber = ((Slider)m.gadget).value;
}else if( m.cmd == 2 ){
toe = ((Slider)m.gadget).value;
}else if( m.cmd == 3 ){
spacer = ((Slider)m.gadget).value;
}
}
}
