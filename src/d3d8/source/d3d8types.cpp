/**
 * Copyright (C) 2015 Patrick Mours. All rights reserved.
 * License: https://github.com/crosire/d3d8to9#license
 */

#include "d3d8types.hpp"
#include <algorithm>

void ConvertCaps(D3DCAPS9 &Input, D3DCAPS8 &Output)
{
	CopyMemory(&Output, &Input, sizeof(Output));

	// Tell application that window mode is supported
	Output.Caps2 |= D3DCAPS2_CANRENDERWINDOWED;
	// Tell application that z-bias is supported
	Output.RasterCaps |= D3DPRASTERCAPS_ZBIAS;
	// Remove unsupported stencil capability
	Output.StencilCaps &= ~D3DSTENCILCAPS_TWOSIDED;
	// Set default pixel shader version to 1.4 for D3D8 compatibility
	Output.PixelShaderVersion = D3DPS_VERSION(1, 4);
	// Set default vertex shader version to 1.1 for D3D8 compatibility
	Output.VertexShaderVersion = D3DVS_VERSION(1, 1);
	// D3D8 can only handle up to 256 for MaxVertexShaderConst
	Output.MaxVertexShaderConst = std::min(256ul, Input.MaxVertexShaderConst);
}

void ConvertAdapterIdentifier(D3DADAPTER_IDENTIFIER9 &Input, D3DADAPTER_IDENTIFIER8 &Output)
{
	CopyMemory(Output.Driver, Input.Driver, MAX_DEVICE_IDENTIFIER_STRING);
	CopyMemory(Output.Description, Input.Description, MAX_DEVICE_IDENTIFIER_STRING);
	Output.DriverVersion = Input.DriverVersion;
	Output.VendorId = Input.VendorId;
	Output.DeviceId = Input.DeviceId;
	Output.SubSysId = Input.SubSysId;
	Output.Revision = Input.Revision;
	Output.DeviceIdentifier = Input.DeviceIdentifier;
	Output.WHQLLevel = Input.WHQLLevel;
}
