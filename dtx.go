// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package opus

// decodeConcealedFrames handles packets with frames of at most one byte, such
// as the TOC-only packets sent during DTX. opus_decode_frame() conceals those
// frames instead of decoding them: it takes the packet's frame size, then runs
// the same concealment as for a lost packet, one frame at a time, decoding any
// longer frames of the packet normally. It reports whether the packet had such
// a frame; other packets are left to the regular decoder.
func (d *Decoder) decodeConcealedFrames(in []byte, out []float32) (handled bool, samplesPerChannel int, err error) {
	if len(in) == 0 {
		return false, 0, nil
	}
	tocHeader := tableOfContentsHeader(in[0])
	// Don't keep references to the caller's packet in the frame scratch.
	defer clear(d.packetFrames[:])
	frames, err := d.packetFramesForConcealment(in, tocHeader)
	if err != nil {
		return true, 0, err
	}
	if !hasConcealedFrame(frames) {
		return false, 0, nil
	}

	cfg := tocHeader.configuration()
	frameSamples := int(int64(d.sampleRate) * int64(cfg.frameDuration().nanoseconds()) / 1000000000)
	if len(out) < len(frames)*frameSamples*d.channels {
		return true, 0, errOutBufferTooSmall
	}
	// Like opus_decode_native(), take the packet's frame size before the
	// frames: concealment works in steps of at most that size.
	d.lastPacketFrameSamples = frameSamples

	frameIn := make([]byte, 0, maxOpusFrameSize+1)
	for i, frame := range frames {
		frameOut := out[i*frameSamples*d.channels : (i+1)*frameSamples*d.channels]
		if len(frame) <= 1 {
			if err = d.concealToFloat32(frameOut); err != nil {
				return true, 0, err
			}

			continue
		}
		frameIn = append(frameIn[:0], byte(tocHeader)&^0b11)
		frameIn = append(frameIn, frame...)
		bandwidth, decodedSampleRate, isStereo, sampleCount, decodedChannelCount, decodeErr := d.decode(frameIn, d.silkBuffer)
		if decodeErr != nil {
			return true, 0, decodeErr
		}
		if _, err = d.finishDecodeToFloat32(frameOut, bandwidth, decodedSampleRate, sampleCount, decodedChannelCount); err != nil {
			return true, 0, err
		}
		d.lastPacketBandwidth = bandwidth
		d.lastPacketIsStereo = isStereo
	}

	return true, len(frames) * frameSamples, nil
}

// packetFramesForConcealment parses the packet's frames without copying.
func (d *Decoder) packetFramesForConcealment(in []byte, tocHeader tableOfContentsHeader) ([][]byte, error) {
	if tocHeader.frameCode() == frameCodeOneFrame {
		if len(in[1:]) > maxOpusFrameSize {
			return nil, errMalformedPacket
		}
		d.packetFrames[0] = in[1:]

		return d.packetFrames[:1], nil
	}

	return parsePacketFramesInto(in, tocHeader, d.packetFrames[:0])
}

func hasConcealedFrame(frames [][]byte) bool {
	for _, frame := range frames {
		if len(frame) <= 1 {
			return true
		}
	}

	return false
}
