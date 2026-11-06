bool pendingRenderState(D3DRENDERSTATETYPE state,uint32_t& value) {
  // RW's pending cache contains 0xffffffff for states it never set. A device
  // query is only valid for that case; otherwise it would miss unflushed state.
  RwD3D8GetRenderState(state,&value);
  if(value!=UINT32_MAX)return true;
  // VC 1.0's dirty-state flush at 0x658201 loads this same device global.
  // The SDK's 0x65f140 "getter" actually destroys cached resources.
  auto device=*reinterpret_cast<IDirect3DDevice8**>(0x7897a8);
  DWORD deviceValue=0;
  if(!device || FAILED(device->GetRenderState(state,&deviceValue)))return false;
  value=deviceValue;return true;
}
bool pendingTextureState(unsigned stage,unsigned state,uint32_t& value) {
  if(stage>=8 || state>=32)return false;
  // Original 0x658310 uses (stage*32+type)*8, with value/dirty pairs.
  value=*reinterpret_cast<const uint32_t*>(0x7876f8+stage*256+state*8);
  if(value!=UINT32_MAX)return true;
  auto device=*reinterpret_cast<IDirect3DDevice8**>(0x7897a8);DWORD actual=0;
  if(!device || FAILED(device->GetTextureStageState(stage,static_cast<D3DTEXTURESTAGESTATETYPE>(state),&actual)))return false;
  value=actual;return true;
}
