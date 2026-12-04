#pragma once
#include "mcrtx/direct/protocol.hpp"
#include "mcrtx/chunks/terrain_pipeline.hpp"
#include "mcrtx/direct/vr.hpp"
#include <remix/remix_native_ext.h>
#if MCRTX_HAS_SKY
#include <remix/remix_sky_ext.h>
#endif
#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <unordered_map>

namespace mcrtx::direct {
class Runtime {
public:
  static Runtime &instance();
  ~Runtime();
  bool start(const std::filesystem::path &library, unsigned width, unsigned height);
  void stop();
  bool submit(Bytes resources, Bytes frame);
  bool control(unsigned operation, int value, float x, float y, std::string text = {});
  std::string error() const;
  std::vector<std::uint32_t> poll(unsigned maxEvents);
  TerrainPipeline &terrain() { return m_terrain; }
  std::array<std::uint64_t, 4> counts() const;
  // The controllers, latest frame's (VR through OpenRemix's XR session).
  VrInput vrInput() const { return m_vr.input(); }
private:
  void run(std::filesystem::path library, unsigned width, unsigned height);
  void resourcePacket(const Bytes &bytes);
  void framePacket(const Bytes &bytes);
  bool terrainPublish();
  void drawTerrain();
  remixapi_Transform terrainTransform(const ChunkKey &key) const;
  static void terrainBlend(remixapi_InstanceInfoBlendEXT &blend, unsigned pass);
  bool rasterBackend() const;
  bool events();
  void setError(const std::string &message);
  void material(std::uint64_t id);
  static void check(remixapi_ErrorCode error);
  struct Material {
    std::uint64_t texture;
    std::uint32_t filter, wrapU, wrapV;
    std::uint64_t emissionTexture=0;
    std::array<float,3> emission{};
    std::array<std::filesystem::path,4> pbr{};
  };
  struct Torch { TerrainTorch source; std::uint64_t id = 0; };
  struct TerrainMesh {
    std::array<remixapi_MeshHandle, 2> handles {};
    std::array<std::uint64_t, 2> fingerprints {};
    std::uint64_t lifetime = 0, world = 0;
    std::array<std::uint64_t, 2> identities {};
    std::vector<Torch> torches;
    // Retained instances (MCRTX_RETAINED_TERRAIN): one per pass, replayed by the
    // runtime each frame. The runtime derives temporal identity from the handle,
    // which lets static chunks join its persistent static set.
    std::array<std::uint64_t, 2> retained {};
    std::array<remixapi_MeshHandle, 2> retainedMeshes {};
    bool visible = true;
    bool fire = false;
  };
#if MCRTX_HAS_RETAINED_INSTANCES
  void retainTerrain(const ChunkKey &key, TerrainMesh &chunk);
  void releaseTerrain(TerrainMesh &chunk);
#endif
  mutable std::mutex m_mutex;
  std::condition_variable m_started;
  std::thread m_worker;
  std::atomic<bool> m_stop {false}, m_running {false};
  bool m_ready = false;
  bool m_grabRequested = false, m_grabApplied = false, m_debugVisible = false;
  std::string m_error;
  Mailbox m_mailbox;
  std::deque<std::function<void()>> m_controls;
  std::deque<remixapi_InputEvent> m_input;
  remixapi_WindowState m_window {};
  remixapi_WindowMetrics m_metrics {};
  remixapi_Interface m_api {};
  remixapi_HMODULE m_library = nullptr;
  PFN_remixapi_PollInputEvents m_poll = nullptr;
  PFN_remixapi_GetWindowMetrics m_getMetrics = nullptr;
  PFN_remixapi_SetTextInputEnabled m_textInput = nullptr;
  PFN_remixapi_GetPresentationCount m_presentCount = nullptr;
  PFN_remixapi_GetTracingStatisticsEXT m_traceStats = nullptr;
  PFN_remixapi_GetDenoisingStatisticsEXT m_denoiseStats = nullptr;
#if MCRTX_HAS_LOCALLIGHT_STATISTICS
  PFN_remixapi_GetLocalLightStatisticsEXT m_localStats = nullptr;
#endif
#if MCRTX_HAS_LOCALLIGHTGUIDING_STATISTICS
  PFN_remixapi_GetLocalLightGuidingStatisticsEXT m_localGuidingStats = nullptr;
#endif
#if MCRTX_HAS_SHADOW_STATISTICS
  PFN_remixapi_GetShadowStatisticsEXT m_shadowStats = nullptr;
#endif
#if MCRTX_HAS_SHARC_STATISTICS
  PFN_remixapi_GetSharcStatisticsEXT m_sharcStats = nullptr;
#endif
#if MCRTX_HAS_LIGHTING_STATISTICS
  PFN_remixapi_GetLightingStatisticsEXT m_lightingStats = nullptr;
#endif
#if MCRTX_HAS_SAMPLING_STATISTICS
  PFN_remixapi_GetSamplingStatisticsEXT m_samplingStats = nullptr;
#endif
  PFN_remixapi_GetBackendCapabilitiesEXT m_backendCaps = nullptr;
#if MCRTX_HAS_RETAINED_INSTANCES
  // OpenRemix's scene instances.
  PFN_remixapi_AddSceneInstancesEXT m_createRetained = nullptr;
  PFN_remixapi_SetSceneInstanceEXT m_updateRetained = nullptr;
  PFN_remixapi_ChangeSceneInstancesEXT m_updateRetainedMany = nullptr;
  PFN_remixapi_RemoveSceneInstancesEXT m_destroyRetained = nullptr;
  PFN_remixapi_DrawSceneInstancesEXT m_drawRetained = nullptr;
#endif
  bool m_useRetained = false;
  Vr m_vr;
  // The view model camera's view (column-major): VR draws the view model at the hand.
  float m_viewModelView[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
  // MCRTX_VR_HAND: the hand at the grip, as offset (meters), yaw pitch roll (degrees), scale.
  float m_handAdjust[4][4] = {};
  // VR: this frame's sky camera, set again once the world camera gives the game's
  // rotation (the vanilla sky's draws carry it; the head's replaces it).
  bool m_skyPending = false;
  remixapi_CameraInfo m_skyInfo = {};
  remixapi_CameraTemporalEXT m_skyTemporal = {};
  float m_handScale = .5f; // the hand size (MCRTX_VR_HAND's last value), also the left arm's
  // x,y,z (meters, grip axes), yaw,pitch,roll (degrees), scale.
  void handAdjust(const float h[7]);
  // Textures whose pixels are rewritten in place (Op::UpdateTexture). Without
  // the runtime's export an update recreates the texture, as before.
  struct DynamicTexture { std::uint32_t width = 0, height = 0; remixapi_Format format {}; bool dynamic = false; };
  std::unordered_map<std::uint64_t, DynamicTexture> m_dynamicTextures;
#if MCRTX_HAS_DYNAMIC_TEXTURES
  PFN_remixapi_UpdateTextureEXT m_updateTexture = nullptr;
  PFN_remixapi_UpdateUITextureRegionEXT m_updateUiTexture = nullptr;
#endif
  void createTexture(std::uint64_t id, const remixapi_TextureInfo &info, bool dynamic);
  // Weather (and, opted in, particles) as soft sprites lit by the scene.
  bool m_weatherSprites = true, m_particleSprites = false, m_spriteLit = false;
  // Vanilla's fog (MCRTX_FOG) and the last state given to the runtime.
  bool m_fog = false;
  remixapi_FogInfo m_lastFog {};
  // The NUMOS sky (MCRTX_SKY=numos, or the runtime menu's Sky tab), driven by
  // the game's time and weather while it renders (poll's state word, bit 4).
  std::atomic<bool> m_numos {false};
  bool m_skyBuilt = false;
  const char *m_skyPreset = nullptr;
#if MCRTX_HAS_SKY
  PFN_remixapi_SetSkyTimeEXT m_skyTime = nullptr;
  PFN_remixapi_SetSkyWeatherPresetEXT m_skyWeather = nullptr;
  PFN_remixapi_GetSkyStateEXT m_skyState = nullptr;
#endif
  void skyUpdate(float angle, float rain, float thunder);
  // Resident sections holding fire: Java keeps the atlas's animation uploaded
  // only while there is one (poll's state word, bit 3).
  std::atomic<int> m_fireSections {0};
  // Water as a translucent body (MCRTX_WATER_TRANSLUCENT=0: the blended texture),
  // and whether this frame's eye is in it (Op::Medium).
  bool m_translucentWater = true, m_cameraInWater = false;
  // The water the camera sees through from inside (MCRTX_UNDERWATER_COLOR "r,g,b",
  // MCRTX_UNDERWATER_DISTANCE): absorbed light becomes this colour lit by the sky.
  remixapi_Float3D m_underwaterColor{};
  float m_underwaterDistance = 0;
  // The water body: its colour over a distance and its refractive index (the
  // client's settings menu, control 8).
  remixapi_Float3D m_waterColor{};
  float m_waterDistance = 0, m_waterIndex = 0;
  std::array<double, 3> m_retainedOrigin {};
  remixapi_LightHandle m_daylight = nullptr;
  std::unordered_map<std::uint64_t, Material> m_materials;
  std::unordered_map<ChunkKey, TerrainMesh, ChunkKeyHash> m_chunks;
  struct TorchLight {
    remixapi_LightHandle handle = nullptr;
    std::array<float, 3> position {}, radiance {};
    float radius = 0;
    bool seen = false;
  };
  std::unordered_map<std::uint64_t, TorchLight> m_torchLights;
  // The lights of the torches in players' hands (the client's control 10), by
  // entity, about the floating origin; drawn with the terrain's lights while
  // held. seen: the definition is the runtime's; a light not held is removed.
  std::unordered_map<int, TorchLight> m_heldLights;
  std::vector<remixapi_LightHandle> m_droppedHeldLights;
  // Control 10 as it arrived (lit, "x,y,z,r,g,b"), applied with the next frame
  // of the client's: the light moves with the camera it was placed for, and
  // does not redraw the frame before it.
  std::unordered_map<int, std::pair<bool, std::array<float, 6>>> m_heldLightChanges;
  bool m_quietControl = false;
  TerrainPipeline m_terrain;
  std::array<double, 3> m_origin {}, m_floatingOrigin {};
  std::array<float, 16> m_view {};
  std::array<float, 16> m_projection {};
  std::shared_ptr<const Bytes> m_lastFrame;
  std::uint64_t m_nextTerrainId = 0x7000000000000000ull;
  std::atomic<std::uint64_t> m_presented {0}, m_fresh {0};
  std::uint64_t m_lastSequence = 0;
  std::uint64_t m_pendingSequence = 0, m_uploadBytes = 0;
  // Presentation count after the last Present, and whether it has advanced
  // between Presents (asynchronous presentation).
  std::uint64_t m_observedPresentations = 0;
  bool m_asyncPresentation = false;
};
}
