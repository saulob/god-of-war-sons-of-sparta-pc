/* CINE_Act2_Port3_s040: every unmuted gameplay clip and every Continue clip, in track order. scripts/skip_dialogue_check.py
 * compares both tables with the assets of each installed build. */
#pragma once

#define PORT3_S040_DURATION 21.933

#define PORT3_S040_CONTINUES(X) X(3.500) X(6.433) X(16.300) X(20.650)

#define PORT3_S040_CLIPS(X) \
    X(20.933, 1.000, ToggleFlagTrueByObject, "Cineflag") \
    X( 9.300, 0.450, PerformAction, "recLaunch") \
    X( 0.350, 0.250, PerformAction, "worldIdleEnter") \
    X( 4.967, 0.250, PerformAction, "worldIdleLoop") \
    X( 3.450, 1.517, PerformAction, "worldSigh") \
    X( 9.750, 0.500, PerformAction, "recLaunch") \
    X(14.100, 1.000, RemoveEffect, "Remove_DisableAllControls") \
    X(14.100, 1.000, RemoveEffect, "CinematicInvincibility") \
    X( 9.250, 0.500, PerformAction, "recLaunch") \
    X( 0.417, 0.483, PerformAction, "miscGestureEnter") \
    X( 0.900, 1.017, PerformAction, "miscGestureLoop") \
    X( 1.917, 0.300, PerformAction, "miscGestureExit") \
    X( 2.217, 0.250, PerformAction, "worldIdleLoop") \
    X( 6.833, 0.250, PerformAction, "worldIdleLoop") \
    X( 6.333, 0.500, PerformAction, "worldNod (but better if worldSnort)") \
    X( 0.010, 0.267, ApplyEffect, "CinematicInvincibility") \
    X( 9.750, 0.500, PerformAction, "recLaunch") \
    X(10.000, 1.250, ActivateCoroutine, "ModuleInvokerClip") \
    X( 9.000, 0.950, Activate, "Skolopendra_SetGameObjectActive") \
    X(20.933, 1.000, DestroySelf, "DestroySelf") \
    X( 9.000, 0.950, PerformAction, "SpawnEnter") \
    X(12.083, 2.100, PerformAction, "attRoar") \
    X( 9.950, 2.083, PerformAction, "spawnReverse") \
    X(12.083, 0.517, Teleporter, "TeleporterClip") \
    X( 8.667, 0.500, Activate, "ModuleInvokerClip") \
    X( 8.667, 1.000, Activate, "SkolopendraSpawnEnter_VFX") \
    X(12.517, 0.633, ActivateForce, "StartLauncher") \
    X(14.100, 0.633, Deactivate, "StartLauncher") \
    X(14.100, 0.500, Activate, "StartFight") \
    X( 8.667, 0.550, Screenshake, "LargeGroundSlam") \
    X(11.450, 1.733, Screenshake, "HorizontalStrongShake") \
    X(12.700, 0.483, ActivateCoroutine, "YK/YD_Move") \
    X( 9.000, 0.500, ControllerHaptics, "ModuleInvokerClip") \
    X( 8.767, 0.233, ControllerHaptics, "ModuleInvokerClip")
