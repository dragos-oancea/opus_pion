// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package opus

import (
	"compress/gzip"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"hash/fnv"
	"io"
	"os"
	"testing"

	"github.com/stretchr/testify/require"
)

func dtxPCMHash(pcm []int16) string {
	hash := fnv.New64a()
	var sample [2]byte
	for _, value := range pcm {
		binary.LittleEndian.PutUint16(sample[:], uint16(value)) //nolint:gosec // Hash the int16 bit pattern.
		_, _ = hash.Write(sample[:])
	}

	return fmt.Sprintf("%016x", hash.Sum64())
}

// dtxReferenceKnownGap names an existing decoder difference unrelated to DTX
// that the case runs into.
func dtxReferenceKnownGap(profile, plan, encoderChannels, channels, rate int) string {
	switch {
	case profile == 1 && plan == 1:
		return "losses in 10 ms SILK streams need DecodePLC to accept 10 ms"
	case profile >= 5 && encoderChannels == 2 && channels == 1 && rate >= 24000:
		// Fails on a regular packet, before any DTX packet.
		return "Hybrid/CELT stereo to mono output at 24/48 kHz does not match libopus yet"
	}

	return ""
}

// TestDecodeDTXReference requires streams with DTX (TOC-only packets during
// silence) to decode exactly like libopus, with and without losses. See
// testdata/short-plc/dtx-corpus.c.
//
//nolint:cyclop // One loop checks every step of the reference streams.
func TestDecodeDTXReference(t *testing.T) {
	file, err := os.Open("testdata/short-plc/dtx-corpus.json.gz")
	require.NoError(t, err)
	t.Cleanup(func() { require.NoError(t, file.Close()) })
	reader, err := gzip.NewReader(file)
	require.NoError(t, err)
	t.Cleanup(func() { require.NoError(t, reader.Close()) })
	var reference struct {
		Pin   string
		Cases []struct {
			Profile, Plan, EncoderChannels, Channels, Rate int
			Steps                                          []struct {
				Packet  string
				Samples int
				Range   uint32
				Hash    string
			}
		}
	}
	jsonReader := json.NewDecoder(reader)
	jsonReader.DisallowUnknownFields()
	require.NoError(t, jsonReader.Decode(&reference))
	require.ErrorIs(t, jsonReader.Decode(new(any)), io.EOF)
	require.Equal(t, "22244de5a79bd1d6d623c32e72bf1954b56235be", reference.Pin)
	require.Len(t, reference.Cases, 8*3*20)

	dtxPackets := 0
	for _, scenario := range reference.Cases {
		name := fmt.Sprintf("profile%d/plan%d/enc%d/dec%d/rate%d", scenario.Profile, scenario.Plan,
			scenario.EncoderChannels, scenario.Channels, scenario.Rate)
		t.Run(name, func(t *testing.T) {
			if gap := dtxReferenceKnownGap(scenario.Profile, scenario.Plan, scenario.EncoderChannels,
				scenario.Channels, scenario.Rate); gap != "" {
				t.Skip(gap)
			}
			decoder, err := NewDecoderWithOutput(scenario.Rate, scenario.Channels)
			require.NoError(t, err)
			for step, frame := range scenario.Steps {
				out := make([]int16, frame.Samples*scenario.Channels)
				if frame.Packet == "" {
					require.NoError(t, decoder.DecodePLC(out), "step %d", step)
				} else {
					packet, err := hex.DecodeString(frame.Packet)
					require.NoError(t, err)
					if len(packet) <= 2 {
						dtxPackets++
					}
					count, err := decoder.DecodeToInt16(packet, out)
					require.NoError(t, err, "step %d", step)
					require.Equal(t, frame.Samples, count, "step %d", step)
				}
				require.Equal(t, frame.Range, decoder.rangeFinal, "step %d range", step)
				require.Equal(t, frame.Hash, dtxPCMHash(out), "step %d packet %q PCM", step, frame.Packet)
			}
		})
	}
	require.Positive(t, dtxPackets, "fixture must contain DTX packets")
}

func TestDecodeConcealedFramesErrors(t *testing.T) {
	decoder, err := NewDecoderWithOutput(48000, 1)
	require.NoError(t, err)
	out := make([]int16, 5760)

	oversized := make([]byte, 2+maxOpusFrameSize)
	oversized[0] = byte(9<<3) | byte(frameCodeOneFrame)
	_, err = decoder.DecodeToInt16(oversized, out)
	require.ErrorIs(t, err, errMalformedPacket)

	// A code 3 packet that declares no frames.
	_, err = decoder.DecodeToInt16([]byte{byte(9<<3) | byte(frameCodeArbitraryFrames), 0}, out)
	require.Error(t, err)

	// Two TOC-only frames need room for 40 ms.
	_, err = decoder.DecodeToInt16([]byte{byte(9<<3) | byte(frameCodeTwoEqualFrames)}, out[:960])
	require.ErrorIs(t, err, errOutBufferTooSmall)
	count, err := decoder.DecodeToInt16([]byte{byte(9<<3) | byte(frameCodeTwoEqualFrames)}, out[:1920])
	require.NoError(t, err)
	require.Equal(t, 1920, count)
}
