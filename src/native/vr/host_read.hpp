#pragma once

#include "../../vr/transport.hpp"

namespace xi12::native
{
	// The headset program's view, read once a frame (VrProducer::begin_frame). Its write is two counter steps around a
	// 184-byte copy, well under a microsecond: a read caught inside it is tried again at once. Still inside it, Windows took
	// the headset program's thread off the processor between the two steps, which lasts a scheduling slice (15.6 ms) or
	// rarely a few: this frame keeps the last view read whole while that view is at most `kept_age` old, instead of the
	// headset dropping to flat for a frame. Past that the headset program is gone or stuck: no view, as before.
	struct HostRead
	{
		enum Result { None, Fresh, Kept };
		vr::HostState last{};   // the last view read whole
		uint32_t run = 0;       // frames in a row that kept it (the reader logs and clears it)

		Result read(vr::Header &header, int64_t now, int64_t kept_age, vr::HostState &host)
		{
			for (int tries = 0; tries < 4; ++tries)
			{
				if (vr::snapshot(header.host_sequence, header.host, host))
				{
					last = host;
					return Fresh;
				}
				YieldProcessor();
			}
			if (now - last.qpc > kept_age)
				return None;
			host = last;
			++run;
			return Kept;
		}
	};
}
