#pragma once
#include "legacy_capture.h"
#include "mesh_asset_cache.h"
#define XXH_INLINE_ALL
#include "asset_xxhash.h"
namespace vcasset {
template<class Material> inline Key Fingerprint(uint64_t ruleFingerprint,int model,bool attributes,bool zeroMaterial,
    const std::vector<vclegacy::DrawCapture>& captured,const std::vector<Material>& prepared) {
    XXH3_state_t state;XXH3_128bits_reset(&state);
    const auto feed=[&](const auto& value){XXH3_128bits_update(&state,&value,sizeof(value));};
    feed(ruleFingerprint);feed(model);feed(attributes);feed(zeroMaterial);
    const uint64_t count=captured.size();feed(count);
    for(size_t i=0;i<captured.size();++i){
      const auto& d=captured[i];const auto& m=prepared[i];
      feed(d.materialSlot);feed(d.ordinal);feed(d.sourceFvf);feed(d.originalVertexAttributes);
      feed(d.cullMode);feed(d.blend);feed(d.legacyDrawHash);feed(d.legacyGeometryHash);feed(d.textureHash);
      feed(m.addressing);feed(m.textured);
      const uint64_t nv=d.vertices.size(),ni=d.indices.size();feed(nv);feed(ni);
      XXH3_128bits_update(&state,d.vertices.data(),d.vertices.size()*sizeof(vcmesh::Vertex));
      XXH3_128bits_update(&state,d.indices.data(),d.indices.size()*sizeof(uint32_t));
    }
    const auto hash=XXH3_128bits_digest(&state);return {hash.low64,hash.high64};
  }
}
