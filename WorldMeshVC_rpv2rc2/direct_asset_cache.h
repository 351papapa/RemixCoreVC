#pragma once
// Included inside WorldMesh after the existing mesh/cache/hash declarations.
// No RenderWare, COM or API handles participate in reusable asset identity.
struct DirectAssetKeyState {
  uint64_t ruleFingerprint=0;
  uint32_t geometryFlags=0,cull=0,vertexAttributeFlags=0;
  bool originalAttributes=false,zeroMaterial=false,nativeLayout=false;
};
template<class Material>
static vcasset::Key directAssetFingerprint(const DirectAssetKeyState& state,
    const std::vector<vcmesh::Surface>& surfaces,const std::vector<uint64_t>& identities,
    const std::vector<Material>& materials,const std::vector<vcgroup::Plan>& plans,
    const uint32_t* nativeFvfs) {
  XXH3_state_t hash;
  // A separate seed and version tag separate this CPU-direct domain from the
  // captured asset fingerprint, even when their uploaded bytes happen to match.
  constexpr uint64_t domain=0x5643444952454354ull; // "VCDIRECT"
  constexpr uint32_t version=1;
  XXH3_128bits_reset_withSeed(&hash,domain);
  const auto feed=[&](const auto& value){XXH3_128bits_update(&hash,&value,sizeof(value));};
  feed(domain);feed(version);feed(state.ruleFingerprint);feed(state.geometryFlags);
  feed(state.cull);feed(state.vertexAttributeFlags);feed(state.originalAttributes);
  feed(state.zeroMaterial);feed(state.nativeLayout);
  const uint64_t count=surfaces.size();feed(count);
  for(size_t i=0;i<surfaces.size();++i) {
    const auto& surface=surfaces[i];const auto& material=materials[i];
    const uint64_t ordinal=i;feed(ordinal);feed(surface.materialIndex);feed(identities[i]);
    const uint32_t fvf=state.nativeLayout?nativeFvfs[i]:0;feed(fvf);
    feed(material.slot);feed(material.textureHash);feed(material.addressing);feed(material.textured);
    const uint64_t pathSize=material.texturePath.size();feed(pathSize);
    XXH3_128bits_update(&hash,material.texturePath.data(),pathSize*sizeof(wchar_t));
    const uint64_t vertices=surface.vertices.size(),indices=surface.indices.size();feed(vertices);feed(indices);
    XXH3_128bits_update(&hash,surface.vertices.data(),surface.vertices.size()*sizeof(vcmesh::Vertex));
    XXH3_128bits_update(&hash,surface.indices.data(),surface.indices.size()*sizeof(uint32_t));
  }
  const uint64_t groups=plans.size();feed(groups);
  for(const auto& plan:plans) {
    const uint64_t first=plan.first,count=plan.count;feed(first);feed(count);
    feed(plan.cull);feed(plan.blend);
  }
  const auto result=XXH3_128bits_digest(&hash);return {result.low64,result.high64};
}
