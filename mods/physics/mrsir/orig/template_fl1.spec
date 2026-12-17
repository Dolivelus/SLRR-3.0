1	package java.game.parts.running_gear.fl_susp;
3	import java.render.osd.*;
import java.io.*;
import java.util.*;
import java.util.resource.*;
import java.game.*;
import java.game.cars.*;
import java.game.parts.*;
import java.game.parts.bodypart.*;
import java.game.parts.enginepart.*;
import java.game.parts.rgearpart.*;
14	public class MrSir_FL_strut_1 extends Suspension{
16	float default_camber, default_toe, default_spacer;
17	int old_camber = 0;
18	float max_camber = 4.5;
19	float min_camber = -4.5;
20	int old_toe = 0;
21	float max_toe = 2.0;
22	float min_toe = -2.0;
23	int old_spacer = 0;
24	float spacer = 0.0;
25	float max_spacer = 0.2;
26	float min_spacer = 0.0;
28	public MrSir_FL_strut_1( int id ){
29	super( id );
31	name = "MrSir Front Left Adjustable Strut 1";
33	value = tHUF2USD(50.0);
34	brand_new_prestige_value = 30.0;
36	VICx = 1.446;
37	VICy = -0.125;
39	LICy = -0.13;
40	LICz = 0.8;
42	default_camber = 0.0;
43	default_toe = 0.0;
44	default_spacer = 0.0;
46	camber = 0.0;
47	toe = 0.0;
48	spacer = 0.0;
49	side = SD_LEFT;
50	}
52	public void updatevariables(){
53	if (!the_car)
54	getCar_LocalVersion();
55	if (the_car){
56	int i = getWheelID();
57	WheelRef whl = the_car.getWheel(i);
58	if (whl){
59	whl.setArm(0.296, 0.294, 0.03, 0.0, 0.0, 0.0, 1.0);
60	whl.setHub(0.0, -0.077+side*spacer, -0.043, -0.004, 0.071+side*camber*DEG2RAD, 0.407, 0.0+side*toe*DEG2RAD, 0.071, 0.407, 0.0);
61	the_car.setSlotPos(101+i, new Vector3(-0.124, 0, 0), null);
62	the_car.setSlotPos(111+i, new Vector3(-0.113, 0, 0), null);
63	setRollCenter(whl);
64	setSuspensionGeometry(whl);
66	}}
67	}
70	public void load( File saveGame ){
71	super.load( saveGame );
73	int save_ver = saveGame.readInt();
75	if (save_ver >= 1){
77	camber = saveGame.readFloat();
78	toe = saveGame.readFloat();
79	spacer = saveGame.readFloat();
80	}
81	}
84	public void save( File saveGame ){
85	super.save( saveGame );
87	int save_ver = 2;
89	saveGame.write( save_ver );
90	if (save_ver >= 1){
92	saveGame.write( camber );
93	saveGame.write( toe );
94	saveGame.write( spacer );
95	}
96	}
99	public int isTuneable(){
100	return 1;
101	}
103	public void buildTuningMenu( Menu m ){
104	old_camber = camber;
105	old_toe = toe;
106	old_spacer = spacer;
107	m.addItem( "Camber", 1, camber, min_camber, max_camber, (max_camber-min_camber)/0.5+1, null ).printValue("   %1.1f Degrees");
108	m.addItem( "Toe", 2, toe, min_toe, max_toe, (max_toe-min_toe)/0.1+1, null ).printValue("   %1.1f Degrees");
109	m.addItem( "Spacer", 3, spacer, min_spacer, max_spacer, (max_spacer-min_spacer)/0.0001+1, null ).printValue("   %1.4f m");
110	m.addItem( "Reset to factory defaults", 0 );
111	GameLogic.player.car.wakeUp();
112	}
114	public void endTuningSession( int cancelled ){
115	if( cancelled ){
116	camber = old_camber;
117	toe = old_toe;
118	spacer = old_spacer;
119	}else{
120	if (camber != old_camber)
121	GameLogic.spendTime(5*60);
122	if (toe != old_toe)
123	GameLogic.spendTime(5*60);
124	if (spacer != old_spacer)
125	GameLogic.spendTime(5*60);
126	getCar_LocalVersion();
127	if (the_car)
128	the_car.forceUpdate();
129	}
130	}
132	public void handleMessage( Event m ){
133	if( m.cmd == 0 ){
134	camber = default_camber;
135	toe = default_toe;
136	spacer = default_spacer;
137	m.gadget.osd.findGadget( this, 1 ).setValue( camber );
138	m.gadget.osd.findGadget( this, 2 ).setValue( toe );
139	m.gadget.osd.findGadget( this, 3 ).setValue( spacer );
140	}else if( m.cmd == 1 ){
141	camber = ((Slider)m.gadget).value;
142	}else if( m.cmd == 2 ){
143	toe = ((Slider)m.gadget).value;
144	}else if( m.cmd == 3 ){
145	spacer = ((Slider)m.gadget).value;
146	}
147	}
148	}
