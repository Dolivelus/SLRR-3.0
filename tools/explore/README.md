# Exploration scripts

Scripted runs (`--engine ... @tools/explore/NAME.args`, or a runner job
`NAME NAME.args FRAMES MODE`) that reach screens the 12 check scripts do not.
Frames count only frames that are not loading. The garage ones all start with
the career prefix of `tools/garage_script.args` (new career, buy the Duhen at
Joe's, back in the garage by frame 1450), then click one thing.

| script | what it does |
|---|---|
| e_m0 | main menu: Quickrace (race setup, Valo City map) |
| e_m1 | Load career dialog |
| e_m2 | Select track (track selector) |
| e_m3 | Demo (an AI race at night, back to the main menu) |
| e_m4 | Options |
| e_m5 | Load car dialog |
| e_m6 | Credits |
| e_m7 | Select car (car selector) |
| e_g0 | garage: track selector |
| e_g1 | Race of Champions flyer |
| e_g2 | driver selector |
| e_g3 | car lot |
| e_g4 | new car dealer |
| e_g5 | used car dealer (selling your car) |
| e_g6 | parts catalog |
| e_g7 | club information |
| e_g8 | car information |
| e_g9 | install / remove parts mode |
| e_g10 | fine tune mode |
| e_g11 | body paint mode |
| e_g12 | dyno |
| e_g13 / e_g14 | advance time 1 hour / 6 hours |
| e_g15 | back to the main menu |
| e_g16 | the lift |
| x_opt | options: video, sound, control, game, advanced (each opened and closed), then the credits |
| x_cs | car selector: Ambulance, colour, lights, Police, take it: single car mode garage |
| x_cat | catalog: index, Engine |
| x_nd | new car dealer: next car three times, car information |
| x_info | car information: engine, financial, records pages |
| x_lot | car lot: arrows through the cars |
| x_dyno | dyno and its buttons |
| x_paint, x_paint2 | paint mode, a colour, painting the car (crashed until a Direct3D resource's GetDevice returned the device and StretchRect copied) |
| x_qr2 | quick race against Joe Robertson, driving, Enter at the end |
| x_roc4..8 | the `letmeroc` cheat (typed in the garage; the game checks it when the fine-tune button is pressed), the ROC pit garage, the bracket (x_roc8); x_roc6 starts the ROC race: a script error loading an opponent's car (Part.load line 149: a part type the engine cannot resolve) and then a fault in Thread_evalName |
| x_shopv | parts catalog: Vehicle, every chassis of the two pages (each loads its model), the Chassis tab |
| x_shopr | catalog: Running gear, Rims 17 inch, buying a rim |
| x_shope2 | catalog: Engine, I4 and rotary engine, buying a part, then install mode |
| x_shopb | catalog: Body, Body panels, buying the trunk door |
| x_inst, x_inst2 | after buying: back to the garage, install mode, parts from the bin, parts taken off the car |
| x_pt0, x_pt2 | paint mode with the first and third tool buttons (the spray: Painter at the picked point on the car) and a burst of clicks across the car; crashed in the allocator until arguments cast to (double) went as 8 bytes (rewrite 0x4291E0's call of Engine_CallNamedMethod) |
| x_ftd2 | fine tune mode: parts clicked, the TUNE PART dialog's slider, OK; then paint mode and a burst of clicks |
