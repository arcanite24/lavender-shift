#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace lavender_shift::native_renderer::forzatech_bridge {

// Verified Xbox 360 Forza Horizon 2 TU2 (4D530AA4) car/dynamics/livery/damage/mirror layout.
// Every address and offset below is traced directly from TU2 PPC codegen (lavender_shift_recomp).
struct Fh2CarL4Layout {
  // CCar offsets
  static constexpr uint32_t kCarDynamicsOfs = 0x2D90u;      // CCar -> ICarDynamics*
  static constexpr uint32_t kCarPresentationOfs = 0x2D94u;  // CCar -> ICarPresentation*
  static constexpr uint32_t kCarDriverPtrOfs = 11724u;      // CCar -> CDriver*
  static constexpr uint32_t kCarDriverTypeOfs = 11728u;     // 0=player, 4=traffic/SLOD
  static constexpr uint32_t kCarIdOfs = 11856u;             // Data_Car Id
  static constexpr uint32_t kCarLiveryResOfs = 12292u;      // CCarLiveryResource*
  static constexpr uint32_t kCarMediaNameOfs = 12388u;      // MSVC std::string media name
  static constexpr uint32_t kCarModelShortOfs = 12476u;     // ModelShort StringHandle
  static constexpr uint32_t kCarDirtFallbackOfs = 15432u;   // f32 body dirt fallback
  // Verified TU2 CCar headlight state (sub_824FA850 / recomp.16.cpp:10355-10370 / recomp.7.cpp:9768).
  static constexpr uint32_t kCarAutoHeadlightsEnabledOfs = 15604u;  // u8 auto-headlights enabled
  static constexpr uint32_t kCarHeadlightsSuppressedOfs = 15605u;   // u8 suppressed (pop-up cover / forced off)
  static constexpr uint32_t kCarHeadlightsOnOfs = 15606u;           // u8 authoritative headlights_on bool
  static constexpr uint32_t kCarUpdateAutoHeadlightsAddr = 0x824FA850u;
  static constexpr uint32_t kCarHeadlightsStaggerProbGlobal = 0x83350B8Cu;
  // Verified TU2 CCar authoritative damped steering wheel state (sub_82531280 / sub_825365B8 ->
  // CCarPresentation::vt[+184] 0x82F62D98 -> sub_82F60DA0 -> pres+5212).
  static constexpr uint32_t kCarSteerWheelRadOfs = 15728u;        // 0x3D70 f32 damped angle (rad)
  static constexpr uint32_t kCarSteerWheelVelOfs = 15732u;        // 0x3D74 f32 Kinect spring vel
  static constexpr uint32_t kCarSteerWheelOffsetOfs = 15736u;     // 0x3D78 f32 wheel angle offset (rad)
  static constexpr uint32_t kCarUpdateSteerWheelAddr = 0x82531280u;
  static constexpr uint32_t kSteerWheelMaxRadGlobal = 0x8334ECA4u;    // pi/2 = 1.57079637f
  static constexpr uint32_t kSteerWheelPadDegGlobal = 0x83351D24u;    // 230.0f deg
  static constexpr uint32_t kSteerWheelWheelDegGlobal = 0x83351D20u;  // 900.0f deg
  static constexpr float kMaxSteerWheelRad = 6.2831853f;
  static constexpr float kMaxSteerWheelOffsetRad = 3.1415927f;

  // CRigidBody / ICarDynamics offsets (body = dyn - 0xAD0; sub_82EC4468 / sub_82E9BF10 / sub_82ED3E18)
  static constexpr uint32_t kBodyFromDynDelta = 0xAD0u;
  static constexpr uint32_t kBodyRxOfs = 0x70u;
  static constexpr uint32_t kBodyRyOfs = 0x80u;
  static constexpr uint32_t kBodyRzOfs = 0x90u;
  static constexpr uint32_t kBodyVelOfs = 0xC0u;
  static constexpr uint32_t kBodyCgOffOfs = 0x150u;         // (body + 16) + 320 vec4 local CG-to-model
  static constexpr uint32_t kBodyWorldCgOfs = 0x4EE0u;      // copied from body+0xB0 by sub_82ED4F10

  // CWheel array on ICarDynamics (dyn + 3936 + gw * 1040; sub_82EC4468 / sub_82EA95A8 /
  // sub_82EA8B70 CCarDynamics::vt[+564] / sub_82EA8B88 vt[+568] / sub_825062A8 UpdateWheelPresentation).
  static constexpr uint32_t kWheelArrayOfs = 3936u;
  static constexpr uint32_t kWheelStride = 1040u;
  static constexpr uint32_t kWheelSpinOfs = 8u;
  static constexpr uint32_t kWheelOmegaOfs = 12u;
  static constexpr uint32_t kWheelContactPosOfs = 208u;
  static constexpr uint32_t kWheelHubPosOfs = 224u;          // vec4 world visual wheel hub (sub_82EA8B70)
  static constexpr uint32_t kWheelFwdFallbackOfs = 272u;
  static constexpr uint32_t kWheelVisualFwdOfs = 320u;      // dyn + 4256 (recomp.32.cpp:109717)
  static constexpr uint32_t kWheelSurfaceOfs = 337u;
  static constexpr uint32_t kWheelSlipRatioOfs = 496u;
  static constexpr uint32_t kWheelSlipAngleOfs = 520u;
  static constexpr uint32_t kWheelContactOfs = 800u;
  static constexpr uint32_t kWheelRadiusOfs = 832u;
  static constexpr double kWheelHubMaxDistSq = 16.0;         // reject hubs >= 4.0 m from chassis origin

  // CCarPresentation offsets (recomp.18.cpp:2574, recomp.32/43, sub_82F64DC0, sub_8247ACB0)
  static constexpr uint32_t kPresChassisMatrixOfs = 912u;         // 4x4 chassis world matrix -> car_model+800
  static constexpr uint32_t kPresSteerWheelRadOfs = 5212u;        // 0x145C f32 <- car+15728 + car+15736
  static constexpr uint32_t kPresSetSteerWheelVt184Addr = 0x82F62D98u;
  static constexpr uint32_t kPresSetSteerWheelImplAddr = 0x82F60DA0u;
  static constexpr uint32_t kPresDamageVoxelsOfs = 5228u;         // float[8000] 10x10x10 voxel grid
  static constexpr uint32_t kPresDamageDirtyOfs = 5248u;          // u8 voxel dirty flag
  static constexpr uint32_t kPresBackfireEmitterOfs = 5520u;      // CParticleEmitter* ("Backfire%d", sub_82F64DC0)
  static constexpr uint32_t kPresBackfireTimerActiveOfs = 5652u;  // u8 CBackfireTimer active (sub_8247ACB0)
  static constexpr uint32_t kPresBackfireTimerRemMsOfs = 5656u;   // f32 remaining ms (sub_8247B520 / sub_823F9410)
  static constexpr uint32_t kPresCarModelOfs = 5676u;             // CCarModel*

  // Verified TU2 Camera vtables & GetNearPlane (+32) sources (sub_829BB418 / sub_82B24790).
  static constexpr uint32_t kCamControllerActiveCamOfs = 20u;     // controller + 20 -> CCameraBase*
  static constexpr uint32_t kVtCamCockpit = 0x8209B6D4u;          // base vt[+32] 0.30f; cockpit pass uses CarAttribs <CockpitNearPlane> 0.10f
  static constexpr uint32_t kVtCamDriver = 0x8209B7D4u;           // sub_829CE520 -> *(f32*)0x83390590
  static constexpr uint32_t kVtCamHood = 0x8209B754u;             // sub_829CE4B0 -> *(f32*)0x83390254
  static constexpr uint32_t kVtCamBumperHigh = 0x8209B854u;       // sub_829CE5E8 -> *(f32*)0x8339057C
  static constexpr uint32_t kVtCamRearView = 0x8209B9D4u;         // sub_829CE608 -> *(f32*)0x83390588
  static constexpr uint32_t kVtCamFollow = 0x8209AF2Cu;           // sub_829CCC20 -> *(*(cam+192)+24)
  static constexpr uint32_t kVtCamFollowLow = 0x8209AFACu;
  static constexpr uint32_t kVtCamFollowHigh = 0x8209B02Cu;
  static constexpr uint32_t kVtCamFree = 0x8209B0ACu;             // sub_829CCD28 -> *(cam+308)
  static constexpr uint32_t kVtCamFreeTargetCar = 0x8209B144u;
  static constexpr uint32_t kVtCamFreeTrack = 0x8209B1DCu;
  static constexpr uint32_t kVtCamPhotoMode = 0x8209B354u;
  static constexpr uint32_t kCamDriverNearGlobal = 0x83390590u;
  static constexpr uint32_t kCamHoodNearGlobal = 0x83390254u;
  static constexpr uint32_t kCamBumperNearGlobal = 0x8339057Cu;
  static constexpr uint32_t kCamRearViewNearGlobal = 0x83390588u;
  static constexpr uint32_t kCamFollowParamsPtrOfs = 192u;
  static constexpr uint32_t kCamFollowNearOfs = 24u;
  static constexpr uint32_t kCamFreeNearOfs = 308u;
  static constexpr float kCamDefaultNearPlane = 0.30f;            // sub_829B7CC0 (0x820999D8)
  static constexpr float kCamCockpitNearPlane = 0.10f;            // retail CarAttribs.xml <CockpitNearPlane value="0.100000"/>

  // CCarModel / SBakedLiveryTextures offsets (sub_82F26018, sub_8245B330, recomp.36.cpp:111690)
  // Verified TU2 CCarModel geometry model slots (sub_82F1E7B0 / sub_824484C0 / sub_82F23B00 / sub_82F236B0):
  //   car_model + {68, 72, 76} -> CModel* slots (cockpit/exterior/secondary)
  //   geom_model + 124 -> CCarPart** array (4 B stride), + 128 -> u16 part count
  //   part_obj + 4 -> MSVC std::string name, + 280 -> u8 authoritative enabled/visible flag
  //   (cleared to 0 & selectively set to 1 for installed upgrades by sub_82F3BAE8 -> sub_82F211F8;
  //   tested directly by draw gate sub_82F2A350).
  static constexpr uint32_t kModelGeomSlot0Ofs = 68u;
  static constexpr uint32_t kModelGeomSlot1Ofs = 72u;
  static constexpr uint32_t kModelGeomSlot2Ofs = 76u;
  static constexpr uint32_t kGeomModelPartsPtrOfs = 124u;
  static constexpr uint32_t kGeomModelPartsCountOfs = 128u;
  static constexpr uint32_t kGeomPartNameOfs = 4u;
  static constexpr uint32_t kGeomPartEnabledOfs = 280u;
  static constexpr uint32_t kCarModelApplyUpgradesAddr = 0x82F3BAE8u;
  static constexpr uint32_t kCarModelEnablePartAddr = 0x82F211F8u;
  static constexpr uint32_t kCarPartDrawGateAddr = 0x82F2A350u;
  static constexpr uint8_t kUpgradeFlagRollCage = (1u << 0);  // matches SHIFT_CAR_UPGRADE_ROLL_CAGE

  static constexpr uint32_t kModelChassisMatrixOfs = 800u;
  static constexpr uint32_t kModelHasLiveryLod1Ofs = 928u;  // u8 has_pristine_lod1
  static constexpr uint32_t kModelHasLiveryLod0Ofs = 929u;  // u8 has_pristine_lod0
  static constexpr uint32_t kModelLiveryLod1Ofs = 932u;     // CTextureResource* pristine_lod1
  static constexpr uint32_t kModelLiveryLod0Ofs = 936u;     // CTextureResource* pristine_lod0
  static constexpr uint32_t kModelBakedActiveOfs = 985u;    // u8 baked_livery_active
  static constexpr uint32_t kModelBodyDirtOfs = 988u;       // f32 clamped render dirt
  static constexpr uint32_t kModelBakedAltActiveOfs = 1001u;// u8 secondary baked livery flag
  static constexpr uint32_t kModelLiveryAlt0Ofs = 13272u;   // CTextureResource* alt slot 0
  static constexpr uint32_t kModelLiveryAlt1Ofs = 13276u;   // CTextureResource* alt slot 1
  static constexpr uint32_t kModelAabbMinOfs = 32672u;      // float3 car-space damage AABB min
  static constexpr uint32_t kModelAabbMaxOfs = 32688u;      // float3 car-space damage AABB max
  static constexpr uint32_t kModelPartsBeginOfs = 32844u;   // std::vector<CCarSubModel*> begin (8 B stride)
  static constexpr uint32_t kModelPartsEndOfs = 32848u;     // std::vector<CCarSubModel*> end
  static constexpr uint32_t kModelCarIdOfs = 32884u;        // u32 Data_Car Id
  static constexpr uint32_t kModelDriverHandsModeOfs = 32888u;  // u32 (0=Race, 1=FreeRoam, 2=Rally)

  // CCar active-aero animation block (sub_82522980 -> sub_8251CFB0):
  //   +0..+4  : vector<96B> discrete CarAnimationEvents parts (sub_8251CE00 / sub_82525F58 /
  //             sub_825414C0 / sub_82534E08 / sub_82512888)
  //   +16..+20: vector<44B> continuous controllers -> +28..+32 vector<84B> sub-clips (sub_8251CEC0)
  static constexpr uint32_t kCarAnimBaseOfs = 11676u;        // 0x2D9C (right after ICarAudio* +11672)
  static constexpr uint32_t kAnimDiscBeginOfs = 0u;          // vector<CPartAnimState> begin
  static constexpr uint32_t kAnimDiscEndOfs = 4u;            // vector<CPartAnimState> end
  static constexpr uint32_t kAnimDiscStride = 96u;           // li r28, 96 in sub_8251CFB0
  static constexpr uint32_t kAnimDiscPartNameOfs = 0u;       // 28B MSVC BE std::string (<Part Name>)
  static constexpr uint32_t kAnimDiscDefaultStateOfs = 28u;  // 28B MSVC BE std::string (<DefaultState>)
  static constexpr uint32_t kAnimDiscStatesBeginOfs = 56u;   // vector<48B State> begin (sub_82512888)
  static constexpr uint32_t kAnimDiscCurStatePtrOfs = 72u;   // State* current state (+0 Name)
  static constexpr uint32_t kAnimDiscCurTrigPtrOfs = 76u;    // Trigger* active transition
  static constexpr uint32_t kAnimDiscCurTimeOfs = 80u;       // f64 elapsed clip time (seconds)
  static constexpr uint32_t kAnimDiscHoldFlagOfs = 88u;      // u8 copied from trigger+121
  static constexpr uint32_t kAnimDiscPlayingOfs = 89u;       // u8 1 while transitioning
  static constexpr uint32_t kAnimTrigTargetOfs = 0u;         // 28B MSVC BE std::string (<Target>)
  static constexpr uint32_t kAnimTrigAnimNameOfs = 28u;      // 28B MSVC BE std::string (<AnimationName>)
  static constexpr uint32_t kAnimTrigDurationOfs = 100u;     // f32 duration (seconds)
  static constexpr uint32_t kAnimCtrlsBeginOfs = 16u;        // vector<CAnimController> begin
  static constexpr uint32_t kAnimCtrlsEndOfs = 20u;          // vector<CAnimController> end
  static constexpr uint32_t kAnimCtrlStride = 44u;           // li r27, 44 in sub_8251CFB0
  static constexpr uint32_t kAnimClipsBeginOfs = 28u;        // vector<CAnimClip> begin
  static constexpr uint32_t kAnimClipsEndOfs = 32u;          // vector<CAnimClip> end
  static constexpr uint32_t kAnimClipStride = 84u;           // li r26, 84 in sub_8251CEC0
  static constexpr uint32_t kAnimClipMinOfs = 0u;            // f32 min value
  static constexpr uint32_t kAnimClipMaxOfs = 4u;            // f32 max value
  static constexpr uint32_t kAnimClipCurOfs = 12u;           // f32 current value

  // CCarSubModel offsets (sub_82F23820 / sub_82F23878)
  static constexpr uint32_t kPartDetachedOfs = 28u;         // u8 detached (NOT +30!)
  static constexpr uint32_t kPartDetachPendingOfs = 29u;    // u8 detach_pending
  static constexpr uint32_t kPartGlassBrokenOfs = 30u;      // u8 glass_broken
  static constexpr uint32_t kPartDamageOfs = 256u;          // f32 raw part damage

  // CTextureResource -> CTexture -> IDirect3DTexture9 (sub_8244CD18 / sub_82F26018)
  static constexpr uint32_t kTexResState0Ofs = 40u;         // must equal 4 (Loaded)
  static constexpr uint32_t kTexResState1Ofs = 41u;         // must equal 4 (Loaded)
  static constexpr uint8_t kTexResLoadedState = 4u;
  static constexpr uint32_t kTexResCTextureOfs = 168u;      // CTexture*
  static constexpr uint32_t kCTextureD3dTexOfs = 4u;        // IDirect3DTexture9*

  // CRaceStatistics / CRaceStatRecord (sub_82784628)
  static constexpr uint32_t kRaceStatsSingletonAddr = 0x83446B2Cu;
  static constexpr uint32_t kRaceStatsStandingsBeginOfs = 1832u;
  static constexpr uint32_t kRaceStatsStandingsEndOfs = 1836u;
  static constexpr uint32_t kRaceStatRecordCarOfs = 16u;
  static constexpr uint32_t kRaceStatRecordDriverNameOfs = 40u;
  static constexpr uint32_t kRaceStatRecordModelShortOfs = 44u;
  static constexpr uint32_t kRaceStatRecordPlaceOfs = 140u;
  static constexpr uint32_t kRaceStatRecordTotalCarsOfs = 141u;

  // Retail ForzaTech 360 single-camera 384x128 3-band rearview mirror contract.
  static constexpr double kMirrorFovYDeg = 15.0;
  static constexpr double kMirrorAspect = 4.5;
  static constexpr double kMirrorNear = 0.20;
  static constexpr double kMirrorFar = 2500.0;
  static constexpr double kMirrorEyeUpOffsetM = 1.08;
  static constexpr double kMirrorEyeFwdOffsetM = 0.25;
};

struct Fh2PrimeSpawnPolicy {
  static constexpr int kMaxPollAttempts = 1500;                    // 15.0 s at 10 ms per poll
  static constexpr uint64_t kLoadingHoldPrimeCapNs = 10'000'000'000ull;  // 10.0 s
  static constexpr uint64_t kLoadingHoldOuterCapNs = 15'000'000'000ull;  // 15.0 s
  static constexpr double kFocusJumpReprimeMeters = 150.0;
};

inline bool IsFiniteVec3(const float v[3]) {
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline bool IsFiniteVec3d(const double v[3]) {
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

// Validate a 3x3 right-handed orthonormal rotation basis (rejects NaN, zero, scaled, or sheared).
inline bool IsOrthonormalBasis3x3(const float rx[3], const float ry[3], const float rz[3]) {
  if (!IsFiniteVec3(rx) || !IsFiniteVec3(ry) || !IsFiniteVec3(rz)) return false;
  auto dot3 = [](const float a[3], const float b[3]) -> double {
    return double(a[0]) * b[0] + double(a[1]) * b[1] + double(a[2]) * b[2];
  };
  const double lx2 = dot3(rx, rx);
  const double ly2 = dot3(ry, ry);
  const double lz2 = dot3(rz, rz);
  if (std::fabs(lx2 - 1.0) > 0.16 || std::fabs(ly2 - 1.0) > 0.16 || std::fabs(lz2 - 1.0) > 0.16) {
    return false;
  }
  if (std::fabs(dot3(rx, ry)) > 0.10 || std::fabs(dot3(rx, rz)) > 0.10 ||
      std::fabs(dot3(ry, rz)) > 0.10) {
    return false;
  }
  const double det = double(rx[0]) * (double(ry[1]) * rz[2] - double(ry[2]) * rz[1]) -
                     double(rx[1]) * (double(ry[0]) * rz[2] - double(ry[2]) * rz[0]) +
                     double(rx[2]) * (double(ry[0]) * rz[1] - double(ry[1]) * rz[0]);
  return std::isfinite(det) && det > 0.5 && det < 1.5;
}

// Retail CRigidBody::GetWorldTransform: P_chassis_model = CG + R * [body + 0x150].
// Returns false on NaN, degenerate basis, or implausible CG-to-model offset (|component| >= 3.0 m).
inline bool ComputeFh2ExactChassisOrigin(const double cg[3], const float rx[3], const float ry[3],
                                         const float rz[3], const float cg_off[3],
                                         double out_pos[3]) {
  if (!IsFiniteVec3d(cg) || !IsFiniteVec3(cg_off)) return false;
  if (!IsOrthonormalBasis3x3(rx, ry, rz)) return false;
  if (std::fabs(cg_off[0]) >= 3.0f || std::fabs(cg_off[1]) >= 3.0f ||
      std::fabs(cg_off[2]) >= 3.0f) {
    return false;
  }
  out_pos[0] = cg[0] + double(cg_off[0]) * rx[0] + double(cg_off[1]) * ry[0] +
               double(cg_off[2]) * rz[0];
  out_pos[1] = cg[1] + double(cg_off[0]) * rx[1] + double(cg_off[1]) * ry[1] +
               double(cg_off[2]) * rz[1];
  out_pos[2] = cg[2] + double(cg_off[0]) * rx[2] + double(cg_off[1]) * ry[2] +
               double(cg_off[2]) * rz[2];
  return IsFiniteVec3d(out_pos);
}

// Verified TU2 live wheel hub projection into chassis model space:
//   - Chassis origin P_chassis = CG + R * [body + 0x150] (sub_82EB4260 -> sub_82ED3ED0 -> SetTransform).
//   - Visual wheel hub P_hub = *(vec3*)(wb + 224) (CCarDynamics::vt[+564] sub_82EA8B70, used by
//     CCar::UpdateWheelPresentation sub_825062A8 -> SetTireTransform and sub_82EA8B88 hub.y - radius).
//   - Both SetTransform (sub_82F5FE90) and SetTireTransform (sub_82F5F840) share pres+4736, so
//     local_centre = R^T * (P_hub - P_chassis) matches exact retail suspension compression & sag.
// Fails loudly (returns false and zeroes out_local_centre) on NaN, degenerate basis, or stale/runaway
// hub distance (>= 4.0 m from chassis origin).
inline bool ComputeFh2WheelLocalCentre(const double chassis_pos[3],
                                       const double wheel_hub_world[3], const float rx[3],
                                       const float ry[3], const float rz[3],
                                       float out_local_centre[3]) {
  out_local_centre[0] = 0.0f;
  out_local_centre[1] = 0.0f;
  out_local_centre[2] = 0.0f;
  if (!IsFiniteVec3d(chassis_pos) || !IsFiniteVec3d(wheel_hub_world)) return false;
  if (!IsOrthonormalBasis3x3(rx, ry, rz)) return false;
  const double dx = wheel_hub_world[0] - chassis_pos[0];
  const double dy = wheel_hub_world[1] - chassis_pos[1];
  const double dz = wheel_hub_world[2] - chassis_pos[2];
  const double d2 = dx * dx + dy * dy + dz * dz;
  if (!std::isfinite(d2) || d2 >= Fh2CarL4Layout::kWheelHubMaxDistSq) return false;
  const float lx = float(dx * double(rx[0]) + dy * double(rx[1]) + dz * double(rx[2]));
  const float ly = float(dx * double(ry[0]) + dy * double(ry[1]) + dz * double(ry[2]));
  const float lz = float(dx * double(rz[0]) + dy * double(rz[1]) + dz * double(rz[2]));
  if (!std::isfinite(lx) || !std::isfinite(ly) || !std::isfinite(lz)) return false;
  out_local_centre[0] = lx;
  out_local_centre[1] = ly;
  out_local_centre[2] = lz;
  return true;
}

// Derive front wheel steering angle in radians from verified TU2 CWheel visual forward (+320),
// falling back to physics forward (+272), then steer input * 0.65.
// Returns true if computed from a live wheel forward vector.
inline bool ComputeFh2WheelSteerRad(const float visual_fwd[3], const float fallback_fwd[3],
                                    const float rx[3], const float rz[3], float steer_in,
                                    float& out_steer_rad) {
  auto try_fwd = [&](const float wf[3]) -> bool {
    if (!IsFiniteVec3(wf)) return false;
    const float len2 = wf[0] * wf[0] + wf[1] * wf[1] + wf[2] * wf[2];
    if (!std::isfinite(len2) || len2 <= 0.25f || len2 >= 2.25f) return false;
    const float local_x = wf[0] * rx[0] + wf[1] * rx[1] + wf[2] * rx[2];
    const float local_z = wf[0] * rz[0] + wf[1] * rz[1] + wf[2] * rz[2];
    if (!std::isfinite(local_x) || !std::isfinite(local_z)) return false;
    out_steer_rad =
        std::clamp(std::atan2(local_x, std::max(std::fabs(local_z), 0.1f)), -0.75f, 0.75f);
    return true;
  };
  if (try_fwd(visual_fwd)) return true;
  if (try_fwd(fallback_fwd)) return true;
  const float safe_in = std::isfinite(steer_in) ? std::clamp(steer_in, -1.0f, 1.0f) : 0.0f;
  out_steer_rad = safe_in * 0.65f;
  return false;
}

// Decode TU2 CCarModel + 32888 driver_hands_mode guarded by CCarModel + 32884 == expected_car_id.
// Fails loudly (returns false) when car_id is stale/mismatched or mode is out of range (0..2).
inline bool DecodeFh2DriverHandsMode(uint32_t model_car_id, uint32_t raw_hands_mode,
                                     int32_t expected_car_id, uint8_t& out_hands_mode) {
  if (expected_car_id <= 0 || model_car_id == 0u ||
      model_car_id != static_cast<uint32_t>(expected_car_id)) {
    return false;
  }
  if (raw_hands_mode > 2u) return false;
  out_hands_mode = static_cast<uint8_t>(raw_hands_mode);
  return true;
}

enum class Fh2LiveryRejectReason : uint8_t {
  kOk = 0,
  kBakedInactive,
  kSlotDisabled,
  kTextureNotLoaded,
  kInvalidDimensions,
  kUnsupportedFormat,
  kNullBaseAddr,
};

struct Fh2ValidatedLiveryTexture {
  uint32_t base_addr = 0;
  uint32_t data_format = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pitch_px = 0;
  uint32_t endian = 0;
  bool tiled = false;
};

// Validate a guest CTextureResource + IDirect3DTexture9 fetch block for BC1/BC3/RGBA8 livery upload.
// Enforces CTextureResource::IsLoaded ([tex_res+40]==4 && [tex_res+41]==4, sub_8244CD18).
inline Fh2LiveryRejectReason ValidateFh2LiveryTextureResource(
    uint8_t baked_active, uint8_t slot_valid, uint8_t tex_state0, uint8_t tex_state1, uint32_t w0,
    uint32_t w2, uint32_t w3, Fh2ValidatedLiveryTexture& out) {
  out = {};
  if (baked_active == 0u) return Fh2LiveryRejectReason::kBakedInactive;
  if (slot_valid == 0u) return Fh2LiveryRejectReason::kSlotDisabled;
  if (tex_state0 != Fh2CarL4Layout::kTexResLoadedState ||
      tex_state1 != Fh2CarL4Layout::kTexResLoadedState) {
    return Fh2LiveryRejectReason::kTextureNotLoaded;
  }
  const uint32_t base_addr = w2 & ~0xFFFu;
  if (base_addr == 0u) return Fh2LiveryRejectReason::kNullBaseAddr;
  const uint32_t fmt = w2 & 0x3Fu;
  if (fmt != 0x12u && fmt != 0x14u && fmt != 0x06u) {
    return Fh2LiveryRejectReason::kUnsupportedFormat;
  }
  const uint32_t w = (w3 & 0x1FFFu) + 1u;
  const uint32_t h = ((w3 >> 13) & 0x1FFFu) + 1u;
  if (w < 32u || h < 32u || w > 2048u || h > 2048u) {
    return Fh2LiveryRejectReason::kInvalidDimensions;
  }
  out.base_addr = base_addr;
  out.data_format = fmt;
  out.width = w;
  out.height = h;
  out.pitch_px = ((w0 >> 22) & 0x1FFu) * 32u;
  out.endian = (w2 >> 6) & 3u;
  out.tiled = (w0 >> 31) != 0u;
  return Fh2LiveryRejectReason::kOk;
}

// Compute expected guest byte footprint for a validated Xenos livery texture.
inline uint32_t ComputeFh2LiveryByteSize(const Fh2ValidatedLiveryTexture& desc) {
  if (desc.width == 0u || desc.height == 0u) return 0u;
  if (desc.data_format == 0x12u || desc.data_format == 0x14u) {
    const uint32_t bw = (desc.width + 3u) / 4u;
    const uint32_t bh = (desc.height + 3u) / 4u;
    const uint32_t pitch_hint_b = (desc.pitch_px >= desc.width) ? ((desc.pitch_px + 3u) / 4u) : bw;
    const uint32_t pitch_b = desc.tiled ? ((pitch_hint_b + 31u) & ~31u) : pitch_hint_b;
    const uint32_t h_b = desc.tiled ? ((bh + 31u) & ~31u) : bh;
    const uint32_t bpb = (desc.data_format == 0x14u) ? 16u : 8u;
    return pitch_b * h_b * bpb;
  }
  if (desc.data_format == 0x06u) {
    const uint32_t pitch_hint = (desc.pitch_px >= desc.width) ? desc.pitch_px : desc.width;
    const uint32_t pitch = desc.tiled ? ((pitch_hint + 31u) & ~31u) : pitch_hint;
    const uint32_t h_al = desc.tiled ? ((desc.height + 31u) & ~31u) : desc.height;
    return pitch * h_al * 4u;
  }
  return 0u;
}

// Fast 128-point sampled FNV-1a hash over the guest baked livery buffer to detect in-place rebakes
// (e.g. Paintshop / Apply Vinyl overwriting the same base_addr).
inline uint64_t ComputeFh2LiverySampleHash(const uint8_t* data, size_t byte_size) {
  if (!data || byte_size < 8u) return 0ull;
  uint64_t h = 14695981039346656037ull;
  constexpr size_t kSamples = 128u;
  const size_t word_count = byte_size / 8u;
  const size_t step = std::max<size_t>(1u, word_count / kSamples);
  for (size_t wi = 0u, n = 0u; wi < word_count && n < kSamples; wi += step, ++n) {
    uint64_t w = 0ull;
    std::memcpy(&w, data + wi * 8u, sizeof(w));
    h ^= w;
    h *= 1099511628211ull;
  }
  // Always fold the final 8 bytes too.
  uint64_t tail = 0ull;
  std::memcpy(&tail, data + (byte_size - 8u), sizeof(tail));
  h ^= tail;
  h *= 1099511628211ull;
  return h ? h : 1ull;
}

// Determine whether a car's cached native livery must be cleared before sync (world/car swap or
// transition from baked to unbaked).
inline bool ShouldClearFh2CarLiveryCache(bool prev_has_baked, int32_t prev_car_id,
                                         uint32_t prev_track_id, bool cur_has_baked,
                                         int32_t cur_car_id, uint32_t cur_track_id) {
  if (!prev_has_baked) return false;
  if (!cur_has_baked) return true;
  if (prev_track_id != 0u && cur_track_id != 0u && prev_track_id != cur_track_id) return true;
  if (prev_car_id > 0 && cur_car_id > 0 && prev_car_id != cur_car_id) return true;
  return false;
}

struct Fh2PartDamageResult {
  uint32_t detached_bit = 0u;
  uint32_t detach_pending_bit = 0u;
  uint32_t glass_broken_bit = 0u;
  int glass_pane = -1;
  float glass_damage = 0.0f;
  float clamped_damage = 0.0f;
};

// Decode a single TU2 CCarSubModel's damage flags (+28 detached, +29 detach_pending,
// +30 glass_broken, +256 raw_dmg). Returns false on corrupted flag values (> 1) or NaN/out-of-range
// raw damage so structural tests catch offset drift loudly.
inline bool DecodeFh2CarPartDamage(std::string_view part_name_lower, uint8_t detached_byte,
                                   uint8_t detach_pending_byte, uint8_t glass_broken_byte,
                                   float raw_dmg, Fh2PartDamageResult& out) {
  out = {};
  if (detached_byte > 1u || detach_pending_byte > 1u || glass_broken_byte > 1u) {
    return false;
  }
  if (!std::isfinite(raw_dmg) || raw_dmg < 0.0f || raw_dmg > 100.0f) {
    return false;
  }
  out.clamped_damage = std::min(raw_dmg, 1.0f);

  uint32_t part_bit = 0u;
  if (part_name_lower.rfind("bumperf", 0) == 0) part_bit = (1u << 0);
  else if (part_name_lower.rfind("bumperr", 0) == 0) part_bit = (1u << 1);
  else if (part_name_lower.rfind("mirrorl", 0) == 0) part_bit = (1u << 2);
  else if (part_name_lower.rfind("mirrorr", 0) == 0) part_bit = (1u << 3);
  else if (part_name_lower.rfind("wing", 0) == 0 || part_name_lower.rfind("spoiler", 0) == 0) {
    part_bit = (1u << 4);
  } else if (part_name_lower.rfind("exhaustl", 0) == 0) part_bit = (1u << 6);
  else if (part_name_lower.rfind("exhaustr", 0) == 0) part_bit = (1u << 7);
  else if (part_name_lower.rfind("exhaust", 0) == 0) part_bit = (1u << 5);

  if (detached_byte != 0u) out.detached_bit = part_bit;
  if (detach_pending_byte != 0u) out.detach_pending_bit = part_bit;

  const bool is_glass = part_name_lower.rfind("glass", 0) == 0 ||
                        part_name_lower.rfind("lexan", 0) == 0 ||
                        part_name_lower.find("windsh") != std::string_view::npos;
  if (is_glass) {
    int pane = -1;
    if (part_name_lower == "glassf" || part_name_lower == "lexanf" ||
        part_name_lower.find("windsh") != std::string_view::npos) {
      pane = 0;
    } else if (part_name_lower == "glassr" || part_name_lower == "lexanr") {
      pane = 1;
    } else if (part_name_lower.rfind("glassl", 0) == 0 || part_name_lower.rfind("lexanl", 0) == 0 ||
               part_name_lower == "glassfl" || part_name_lower == "glassrl") {
      pane = 2;
    } else if (part_name_lower.rfind("glassr", 0) == 0 || part_name_lower.rfind("lexanr", 0) == 0 ||
               part_name_lower == "glassfr" || part_name_lower == "glassrr") {
      pane = 3;
    } else if (part_name_lower.rfind("glasst", 0) == 0 || part_name_lower.rfind("lexant", 0) == 0) {
      pane = 4;
    }
    if (pane >= 0 && pane < 5) {
      out.glass_pane = pane;
      out.glass_damage = std::clamp(1.0f - std::exp(-raw_dmg), 0.0f, 1.0f);
      if (glass_broken_byte != 0u && pane > 0) {
        out.glass_broken_bit = (1u << static_cast<uint32_t>(pane));
      }
    }
  }
  return true;
}

inline bool ValidateFh2DamageAabb(const float bmin[3], const float bmax[3]) {
  if (!IsFiniteVec3(bmin) || !IsFiniteVec3(bmax)) return false;
  const float dx = bmax[0] - bmin[0];
  const float dy = bmax[1] - bmin[1];
  const float dz = bmax[2] - bmin[2];
  return (dx > 0.2f && dx < 12.0f) && (dy > 0.2f && dy < 12.0f) && (dz > 0.2f && dz < 16.0f);
}

// Retail ForzaTech 360 single-camera 384x128 3-band rearview mirror VP builder.
// Rejects NaN / degenerate car pose loudly by returning false.
inline bool BuildFh2RearviewMirrorVp(const float rx[3], const float ry[3], const float rz[3],
                                     const double car_pos[3], float out_vp[16], float out_eye[3]) {
  if (!IsFiniteVec3d(car_pos) || !IsOrthonormalBasis3x3(rx, ry, rz)) {
    std::memset(out_vp, 0, sizeof(float) * 16u);
    out_eye[0] = out_eye[1] = out_eye[2] = 0.0f;
    return false;
  }
  const double ex = car_pos[0] + double(ry[0]) * Fh2CarL4Layout::kMirrorEyeUpOffsetM +
                    double(rz[0]) * Fh2CarL4Layout::kMirrorEyeFwdOffsetM;
  const double ey = car_pos[1] + double(ry[1]) * Fh2CarL4Layout::kMirrorEyeUpOffsetM +
                    double(rz[1]) * Fh2CarL4Layout::kMirrorEyeFwdOffsetM;
  const double ez = car_pos[2] + double(ry[2]) * Fh2CarL4Layout::kMirrorEyeUpOffsetM +
                    double(rz[2]) * Fh2CarL4Layout::kMirrorEyeFwdOffsetM;
  out_eye[0] = float(ex);
  out_eye[1] = float(ey);
  out_eye[2] = float(ez);

  // Right-handed rear-facing camera (det = +1 so world triangles keep front-face winding;
  // mirror shader flips horizontal U).
  const double r[3] = {-double(rx[0]), -double(rx[1]), -double(rx[2])};
  const double u[3] = {double(ry[0]), double(ry[1]), double(ry[2])};
  const double f[3] = {-double(rz[0]), -double(rz[1]), -double(rz[2])};
  double view[16]{};
  view[0] = r[0];
  view[4] = r[1];
  view[8] = r[2];
  view[12] = -(r[0] * ex + r[1] * ey + r[2] * ez);
  view[1] = u[0];
  view[5] = u[1];
  view[9] = u[2];
  view[13] = -(u[0] * ex + u[1] * ey + u[2] * ez);
  view[2] = -f[0];
  view[6] = -f[1];
  view[10] = -f[2];
  view[14] = (f[0] * ex + f[1] * ey + f[2] * ez);
  view[15] = 1.0;

  constexpr double kPi = 3.14159265358979323846;
  const double fov = Fh2CarL4Layout::kMirrorFovYDeg * kPi / 180.0;
  const double fv = 1.0 / std::tan(fov * 0.5);
  const double zn = Fh2CarL4Layout::kMirrorNear;
  const double zf = Fh2CarL4Layout::kMirrorFar;
  double proj[16]{};
  proj[0] = fv / Fh2CarL4Layout::kMirrorAspect;
  proj[5] = -fv;
  proj[10] = zn / (zf - zn);
  proj[11] = -1.0;
  proj[14] = (zf * zn) / (zf - zn);
  for (int c = 0; c < 4; ++c) {
    for (int row = 0; row < 4; ++row) {
      const double v = proj[0 * 4 + row] * view[c * 4 + 0] + proj[1 * 4 + row] * view[c * 4 + 1] +
                       proj[2 * 4 + row] * view[c * 4 + 2] + proj[3 * 4 + row] * view[c * 4 + 3];
      if (!std::isfinite(v)) return false;
      out_vp[c * 4 + row] = float(v);
    }
  }
  return true;
}

// Strict prime_spawn completion gate: NEVER mark scene_primed when ready == 0 or prime_failed!
inline bool ShouldMarkFh2ScenePrimed(bool has_prime_api, uint8_t ready, bool prime_failed,
                                     bool reprime_needed) {
  if (!has_prime_api) return true;
  if (prime_failed || ready == 0u || reprime_needed) return false;
  return true;
}

// Verified TU2 guest exhaust backfire predicate (sub_8247ACB0 / sub_8247B520 / sub_823F9410 /
// sub_82F64DC0): backfire is active strictly when TU2's CBackfireTimer (+5652 active != 0 &&
// +5656 remaining_ms > 0) is firing OR the car's dedicated "Backfire%d" CParticleEmitter*
// (+5520) currently has live emitted particles. Rejects NaN/garbage timer values loudly.
inline bool EvaluateFh2GuestBackfire(uint8_t timer_active, float timer_rem_ms,
                                     uint32_t emitter_active, uint32_t emitter_particle_count) {
  if (timer_active > 1u) return false;
  const bool timer_live =
      (timer_active == 1u) && std::isfinite(timer_rem_ms) && (timer_rem_ms > 0.0f) &&
      (timer_rem_ms <= 10000.0f);
  const bool emitter_live = (emitter_active != 0u) && (emitter_particle_count > 0u) &&
                            (emitter_particle_count <= 4096u);
  return timer_live || emitter_live;
}

// Describe how a verified TU2 active_cam vtable resolves GetNearPlane (+32, sub_829BB418).
enum class Fh2CamNearSource : uint8_t {
  kConstDefault = 0,
  kGlobalFloat,
  kFollowParamPtr,
  kCameraField,
  kUnknown,
};

struct Fh2CamNearSpec {
  Fh2CamNearSource source = Fh2CamNearSource::kUnknown;
  uint32_t addr_or_ofs = 0u;
  float const_value = Fh2CarL4Layout::kCamDefaultNearPlane;
};

inline Fh2CamNearSpec ClassifyFh2CameraNearPlane(uint32_t active_cam_vtable) {
  switch (active_cam_vtable) {
    case Fh2CarL4Layout::kVtCamCockpit:
      return {Fh2CamNearSource::kConstDefault, 0u, Fh2CarL4Layout::kCamCockpitNearPlane};
    case Fh2CarL4Layout::kVtCamDriver:
      return {Fh2CamNearSource::kGlobalFloat, Fh2CarL4Layout::kCamDriverNearGlobal, 0.0f};
    case Fh2CarL4Layout::kVtCamHood:
      return {Fh2CamNearSource::kGlobalFloat, Fh2CarL4Layout::kCamHoodNearGlobal, 0.0f};
    case Fh2CarL4Layout::kVtCamBumperHigh:
      return {Fh2CamNearSource::kGlobalFloat, Fh2CarL4Layout::kCamBumperNearGlobal, 0.0f};
    case Fh2CarL4Layout::kVtCamRearView:
      return {Fh2CamNearSource::kGlobalFloat, Fh2CarL4Layout::kCamRearViewNearGlobal, 0.0f};
    case Fh2CarL4Layout::kVtCamFollow:
    case Fh2CarL4Layout::kVtCamFollowLow:
    case Fh2CarL4Layout::kVtCamFollowHigh:
      return {Fh2CamNearSource::kFollowParamPtr, Fh2CarL4Layout::kCamFollowParamsPtrOfs, 0.0f};
    case Fh2CarL4Layout::kVtCamFree:
    case Fh2CarL4Layout::kVtCamFreeTargetCar:
    case Fh2CarL4Layout::kVtCamFreeTrack:
    case Fh2CarL4Layout::kVtCamPhotoMode:
      return {Fh2CamNearSource::kCameraField, Fh2CarL4Layout::kCamFreeNearOfs, 0.0f};
    default:
      return {Fh2CamNearSource::kUnknown, 0u, Fh2CarL4Layout::kCamDefaultNearPlane};
  }
}

// Validate a guest-read near plane distance (meters); rejects NaN, <= 0.01 m, or > 5.0 m.
inline bool ValidateFh2CameraNearPlane(float raw_near, float& out_near) {
  if (!std::isfinite(raw_near) || raw_near < 0.02f || raw_near > 5.0f) return false;
  out_near = raw_near;
  return true;
}

// Resolve effective camera near plane for a camera mode: in cockpit view (camera_mode == 2),
// clamp world near planes (e.g. 0.30 m) down to retail CarAttribs <CockpitNearPlane> (0.10 m)
// so the cockpit headliner, sun-visor, and upper windshield frit band are never near-clipped.
inline bool ResolveFh2CameraNearPlane(uint32_t camera_mode, float raw_near, float& out_near) {
  float valid = 0.0f;
  if (!ValidateFh2CameraNearPlane(raw_near, valid)) return false;
  out_near =
      (camera_mode == 2u) ? std::min(valid, Fh2CarL4Layout::kCamCockpitNearPlane) : valid;
  return true;
}

// Decode verified TU2 CCar headlight state (sub_824FA850 / recomp.16.cpp:10355-10370):
// Effective headlamps are ON iff (car+15606 != 0) && (car+15605 == 0).
// Rejects corrupt non-boolean bytes (> 1u) loudly so caller can diagnose/fallback cleanly.
inline bool DecodeFh2GuestHeadlights(uint8_t headlights_on_raw,
                                     uint8_t headlights_suppressed_raw,
                                     bool& out_headlights_on) {
  out_headlights_on = false;
  if (headlights_on_raw > 1u || headlights_suppressed_raw > 1u) return false;
  out_headlights_on = (headlights_on_raw != 0u) && (headlights_suppressed_raw == 0u);
  return true;
}

// Decode verified TU2 CCarPart upgrade visibility (+4 name, +280 u8 enabled set by sub_82F3BAE8 ->
// sub_82F211F8 and gated at draw time by sub_82F2A350) into SHIFT_CAR_UPGRADE_* bitmask flags.
// Rejects corrupt non-boolean bytes (> 1u) loudly; stock/disabled parts (enabled_raw == 0) never
// assert upgrade flags.
inline bool DecodeFh2CarUpgradePartFlag(std::string_view part_name_lower, uint8_t enabled_raw,
                                        uint8_t& out_flags) {
  out_flags = 0u;
  if (enabled_raw > 1u) return false;
  if (enabled_raw == 0u) return true;
  auto matches_family = [&](std::string_view family) -> bool {
    if (part_name_lower == family) return true;
    return part_name_lower.size() > family.size() &&
           part_name_lower.rfind(family, 0) == 0 &&
           part_name_lower[family.size()] == '_';
  };
  if (matches_family("cagerace") || matches_family("rollcagerace")) {
    out_flags = Fh2CarL4Layout::kUpgradeFlagRollCage;
  }
  return true;
}

struct Fh2ActiveAeroDiag {
  uint32_t ctrl_count = 0u;
  uint32_t clip_count = 0u;
  float min_val = 0.0f;
  float max_val = 0.0f;
  float cur_val = 0.0f;
  float max_deploy = 0.0f;
  uint32_t disc_count = 0u;
  uint8_t disc_wing_found = 0u;
  uint8_t disc_playing = 0u;
  char part_name[24]{};
  char state_name[24]{};
  char trig_target[24]{};
};

inline bool Fh2AsciiEqNoCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0u; i < a.size(); ++i) {
    unsigned char ca = static_cast<unsigned char>(a[i]);
    unsigned char cb = static_cast<unsigned char>(b[i]);
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + 32u);
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + 32u);
    if (ca != cb) return false;
  }
  return true;
}

// Strict allowlist from exhaustive scan of all FH2 disc caranimationevents.xml files:
//   parts = {RearWing, RearLowerWing, EngineVent, headlight}. Only RearWing/RearLowerWing
//   drive active rear aero (never EngineVent or pop-up headlights).
inline bool IsFh2ActiveAeroPartName(std::string_view part_name) {
  return Fh2AsciiEqNoCase(part_name, "RearWing") ||
         Fh2AsciiEqNoCase(part_name, "RearLowerWing");
}

// Map verified FH2 RearWing/RearLowerWing state names to [0, 1] deployment.
inline bool DecodeFh2WingStateDeploy(std::string_view state_name, float& out_deploy) {
  out_deploy = 0.0f;
  if (Fh2AsciiEqNoCase(state_name, "Off")) {
    out_deploy = 0.0f;
    return true;
  }
  if (Fh2AsciiEqNoCase(state_name, "DownforceOne") ||
      Fh2AsciiEqNoCase(state_name, "DownforceTwo") ||
      Fh2AsciiEqNoCase(state_name, "DownforceThree") ||
      Fh2AsciiEqNoCase(state_name, "Air-Brake") ||
      Fh2AsciiEqNoCase(state_name, "Brake")) {
    out_deploy = 1.0f;
    return true;
  }
  return false;
}

inline void CopyFh2DiagStr(char* dst, size_t dst_size, std::string_view src) {
  if (!dst || dst_size == 0u) return;
  const size_t n = std::min(src.size(), dst_size - 1u);
  if (n > 0u) std::memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

template <typename AddrValidFn, typename ReadU32Fn, typename ReadBytesFn>
inline bool ReadFh2CarMsvcBeString(AddrValidFn&& addr_valid, ReadU32Fn&& read_u32,
                                    ReadBytesFn&& read_bytes, uint32_t addr, char* out,
                                    size_t out_size, size_t& out_len) {
  out_len = 0u;
  if (!out || out_size == 0u) return false;
  out[0] = '\0';
  if (!addr_valid(addr, 24u)) return false;
  const uint32_t len = read_u32(addr + 16u);
  const uint32_t cap = read_u32(addr + 20u);
  if (len == 0u || len > cap || len >= out_size || cap > 4096u) return false;
  const uint32_t data_addr = (cap < 16u) ? addr : read_u32(addr);
  if (data_addr == 0u || !addr_valid(data_addr, len)) return false;
  if (!read_bytes(data_addr, out, len)) return false;
  out[len] = '\0';
  out_len = len;
  return true;
}

// Read verified TU2 CCar discrete active-aero state machine (car+11676 +0..+4, 96B entries;
// sub_8251CFB0 / sub_82525F58 / sub_8251CE00 / sub_825414C0 / sub_82534E08).
// Filters strictly to RearWing / RearLowerWing so headlight and EngineVent clips never deploy wing.
template <typename AddrValidFn, typename ReadU32Fn, typename ReadU8Fn, typename ReadF32Fn,
          typename ReadBytesFn>
inline bool ReadFh2DiscreteWingDeploy(AddrValidFn&& addr_valid, ReadU32Fn&& read_u32,
                                      ReadU8Fn&& read_u8, ReadF32Fn&& read_f32,
                                      ReadBytesFn&& read_bytes, uint32_t car, float& out_deploy,
                                      Fh2ActiveAeroDiag* out_diag = nullptr) {
  out_deploy = 0.0f;
  if (car == 0u) return false;
  const uint32_t anim_base = car + Fh2CarL4Layout::kCarAnimBaseOfs;
  if (!addr_valid(anim_base + Fh2CarL4Layout::kAnimDiscBeginOfs, 8u)) return false;
  const uint32_t dbeg = read_u32(anim_base + Fh2CarL4Layout::kAnimDiscBeginOfs);
  const uint32_t dend = read_u32(anim_base + Fh2CarL4Layout::kAnimDiscEndOfs);
  if (dbeg == 0u || dend <= dbeg) return false;
  const uint32_t dspan = dend - dbeg;
  if ((dspan % Fh2CarL4Layout::kAnimDiscStride) != 0u ||
      dspan > 16u * Fh2CarL4Layout::kAnimDiscStride || !addr_valid(dbeg, dspan)) {
    return false;
  }
  const uint32_t count = dspan / Fh2CarL4Layout::kAnimDiscStride;
  if (out_diag) out_diag->disc_count = count;
  bool found = false;
  float max_deploy = 0.0f;
  for (uint32_t i = 0u; i < count; ++i) {
    const uint32_t ent = dbeg + i * Fh2CarL4Layout::kAnimDiscStride;
    char part_buf[32]{};
    size_t part_len = 0u;
    if (!ReadFh2CarMsvcBeString(addr_valid, read_u32, read_bytes,
                                ent + Fh2CarL4Layout::kAnimDiscPartNameOfs, part_buf,
                                sizeof(part_buf), part_len)) {
      continue;
    }
    const std::string_view part_sv(part_buf, part_len);
    if (!IsFh2ActiveAeroPartName(part_sv)) continue;

    const uint8_t playing = read_u8(ent + Fh2CarL4Layout::kAnimDiscPlayingOfs);
    if (playing > 1u) continue;

    char state_buf[32]{};
    size_t state_len = 0u;
    float cur_deploy = 0.0f;
    bool have_state = false;
    const uint32_t cur_state_ptr = read_u32(ent + Fh2CarL4Layout::kAnimDiscCurStatePtrOfs);
    if (cur_state_ptr != 0u &&
        ReadFh2CarMsvcBeString(addr_valid, read_u32, read_bytes, cur_state_ptr, state_buf,
                               sizeof(state_buf), state_len)) {
      have_state = DecodeFh2WingStateDeploy(std::string_view(state_buf, state_len), cur_deploy);
    }
    if (!have_state &&
        ReadFh2CarMsvcBeString(addr_valid, read_u32, read_bytes,
                               ent + Fh2CarL4Layout::kAnimDiscDefaultStateOfs, state_buf,
                               sizeof(state_buf), state_len)) {
      have_state = DecodeFh2WingStateDeploy(std::string_view(state_buf, state_len), cur_deploy);
    }

    char trig_buf[32]{};
    size_t trig_len = 0u;
    float part_deploy = cur_deploy;
    bool have_part = have_state;
    const uint32_t trig_ptr = read_u32(ent + Fh2CarL4Layout::kAnimDiscCurTrigPtrOfs);
    if (playing != 0u && trig_ptr != 0u &&
        addr_valid(trig_ptr, Fh2CarL4Layout::kAnimTrigDurationOfs + 4u) &&
        ReadFh2CarMsvcBeString(addr_valid, read_u32, read_bytes,
                               trig_ptr + Fh2CarL4Layout::kAnimTrigTargetOfs, trig_buf,
                               sizeof(trig_buf), trig_len)) {
      float target_deploy = 0.0f;
      if (DecodeFh2WingStateDeploy(std::string_view(trig_buf, trig_len), target_deploy)) {
        const float dur = read_f32(trig_ptr + Fh2CarL4Layout::kAnimTrigDurationOfs);
        const uint64_t tbits =
            (uint64_t(read_u32(ent + Fh2CarL4Layout::kAnimDiscCurTimeOfs)) << 32) |
            uint64_t(read_u32(ent + Fh2CarL4Layout::kAnimDiscCurTimeOfs + 4u));
        double cur_t = 0.0;
        std::memcpy(&cur_t, &tbits, sizeof(cur_t));
        if (std::isfinite(dur) && dur > 1e-3f && std::isfinite(cur_t)) {
          const double alpha = std::clamp(cur_t / double(dur), 0.0, 1.0);
          const float from_deploy = have_state ? cur_deploy : 0.0f;
          part_deploy =
              std::clamp(from_deploy + (target_deploy - from_deploy) * float(alpha), 0.0f, 1.0f);
          have_part = true;
        }
      }
    }

    if (!have_part) continue;
    if (out_diag && (!found || part_deploy >= max_deploy)) {
      out_diag->disc_wing_found = 1u;
      out_diag->disc_playing = playing;
      CopyFh2DiagStr(out_diag->part_name, sizeof(out_diag->part_name), part_sv);
      CopyFh2DiagStr(out_diag->state_name, sizeof(out_diag->state_name),
                     std::string_view(state_buf, state_len));
      CopyFh2DiagStr(out_diag->trig_target, sizeof(out_diag->trig_target),
                     std::string_view(trig_buf, trig_len));
    }
    found = true;
    max_deploy = std::max(max_deploy, part_deploy);
  }
  if (!found) return false;
  out_deploy = max_deploy;
  return true;
}

// Read verified TU2 CCar continuous active-aero deployment (sub_82522980 -> sub_8251CFB0 ->
// sub_8251CEC0): anim_base = car+11676, +16..+20 vector of 44B controllers, each +28..+32 vector
// of 84B clips (+0 min, +4 max, +12 cur), normalized as clamp((cur - min) / (max - min), 0, 1).
// Returns false (and out_deploy=0) when absent, corrupt stride/count, or no valid clips exist.
template <typename AddrValidFn, typename ReadU32Fn, typename ReadF32Fn>
inline bool ReadFh2ActiveAeroDeploy(AddrValidFn&& addr_valid, ReadU32Fn&& read_u32,
                                    ReadF32Fn&& read_f32, uint32_t car, float& out_deploy,
                                    Fh2ActiveAeroDiag* out_diag = nullptr) {
  out_deploy = 0.0f;
  if (out_diag) *out_diag = {};
  if (car == 0u) return false;
  const uint32_t anim_base = car + Fh2CarL4Layout::kCarAnimBaseOfs;
  if (!addr_valid(anim_base + Fh2CarL4Layout::kAnimCtrlsBeginOfs, 8u)) return false;
  const uint32_t cbeg = read_u32(anim_base + Fh2CarL4Layout::kAnimCtrlsBeginOfs);
  const uint32_t cend = read_u32(anim_base + Fh2CarL4Layout::kAnimCtrlsEndOfs);
  if (cbeg == 0u || cend <= cbeg) return false;
  const uint32_t cspan = cend - cbeg;
  if ((cspan % Fh2CarL4Layout::kAnimCtrlStride) != 0u ||
      cspan > 16u * Fh2CarL4Layout::kAnimCtrlStride || !addr_valid(cbeg, cspan)) {
    return false;
  }
  const uint32_t ctrl_count = cspan / Fh2CarL4Layout::kAnimCtrlStride;
  if (out_diag) out_diag->ctrl_count = ctrl_count;
  float max_deploy = 0.0f;
  bool any_clip = false;
  for (uint32_t i = 0u; i < ctrl_count; ++i) {
    const uint32_t ctrl = cbeg + i * Fh2CarL4Layout::kAnimCtrlStride;
    const uint32_t sbeg = read_u32(ctrl + Fh2CarL4Layout::kAnimClipsBeginOfs);
    const uint32_t send = read_u32(ctrl + Fh2CarL4Layout::kAnimClipsEndOfs);
    if (sbeg == 0u || send <= sbeg) continue;
    const uint32_t sspan = send - sbeg;
    if ((sspan % Fh2CarL4Layout::kAnimClipStride) != 0u ||
        sspan > 16u * Fh2CarL4Layout::kAnimClipStride || !addr_valid(sbeg, sspan)) {
      continue;
    }
    const uint32_t clip_count = sspan / Fh2CarL4Layout::kAnimClipStride;
    for (uint32_t s = 0u; s < clip_count; ++s) {
      const uint32_t clip = sbeg + s * Fh2CarL4Layout::kAnimClipStride;
      const float mn = read_f32(clip + Fh2CarL4Layout::kAnimClipMinOfs);
      const float mx = read_f32(clip + Fh2CarL4Layout::kAnimClipMaxOfs);
      const float cur = read_f32(clip + Fh2CarL4Layout::kAnimClipCurOfs);
      if (std::isfinite(mn) && std::isfinite(mx) && std::isfinite(cur) && (mx - mn) > 1e-3f) {
        const float dep = std::clamp((cur - mn) / (mx - mn), 0.0f, 1.0f);
        if (out_diag) {
          ++out_diag->clip_count;
          if (!any_clip || dep >= max_deploy) {
            out_diag->min_val = mn;
            out_diag->max_val = mx;
            out_diag->cur_val = cur;
          }
        }
        any_clip = true;
        max_deploy = std::max(max_deploy, dep);
      }
    }
  }
  if (!any_clip) {
    if (out_diag) *out_diag = {};
    return false;
  }
  if (out_diag) out_diag->max_deploy = max_deploy;
  out_deploy = max_deploy;
  return true;
}

enum class Fh2RaceSteerWheelSource : uint8_t {
  kZero = 0,
  kCarField = 1,
  kPresentationField = 2,
  kControlFallback = 3,
};

// Read verified TU2 authoritative damped steering wheel angle in radians:
//   1. car+15728 + car+15736 (updated by sub_82531280; offset added only when readable & bounded)
//   2. pres+5212 (written by sub_825365B8 -> CCarPresentation::vt[+184] 0x82F62D98 -> sub_82F60DA0)
//   3. clamp(steer_in_fallback, -1, 1) * (pi/2) (0x8334ECA4)
//   4. 0.0f when all sources are missing or non-finite.
template <typename AddrValidFn, typename ReadF32Fn>
inline float ReadFh2RaceSteerWheelRad(uint32_t car, uint32_t pres, float steer_in_fallback,
                                      AddrValidFn&& addr_valid, ReadF32Fn&& read_f32,
                                      Fh2RaceSteerWheelSource* out_source = nullptr) {
  if (car != 0u && addr_valid(car + Fh2CarL4Layout::kCarSteerWheelRadOfs, 4u)) {
    const float ang = read_f32(car + Fh2CarL4Layout::kCarSteerWheelRadOfs);
    if (std::isfinite(ang) && std::fabs(ang) <= Fh2CarL4Layout::kMaxSteerWheelRad) {
      float off = 0.0f;
      if (addr_valid(car + Fh2CarL4Layout::kCarSteerWheelOffsetOfs, 4u)) {
        const float raw_off = read_f32(car + Fh2CarL4Layout::kCarSteerWheelOffsetOfs);
        if (std::isfinite(raw_off) &&
            std::fabs(raw_off) <= Fh2CarL4Layout::kMaxSteerWheelOffsetRad) {
          off = raw_off;
        }
      }
      const float sum = ang + off;
      if (std::isfinite(sum) && std::fabs(sum) <= Fh2CarL4Layout::kMaxSteerWheelRad) {
        if (out_source) *out_source = Fh2RaceSteerWheelSource::kCarField;
        return sum;
      }
    }
  }
  if (pres != 0u && addr_valid(pres + Fh2CarL4Layout::kPresSteerWheelRadOfs, 4u)) {
    const float pv = read_f32(pres + Fh2CarL4Layout::kPresSteerWheelRadOfs);
    if (std::isfinite(pv) && std::fabs(pv) <= Fh2CarL4Layout::kMaxSteerWheelRad) {
      if (out_source) *out_source = Fh2RaceSteerWheelSource::kPresentationField;
      return pv;
    }
  }
  if (std::isfinite(steer_in_fallback)) {
    if (out_source) *out_source = Fh2RaceSteerWheelSource::kControlFallback;
    return std::clamp(steer_in_fallback, -1.0f, 1.0f) * 1.57079637f;
  }
  if (out_source) *out_source = Fh2RaceSteerWheelSource::kZero;
  return 0.0f;
}

}  // namespace lavender_shift::native_renderer::forzatech_bridge
