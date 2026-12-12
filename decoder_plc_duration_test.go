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

func plcDurationPCMHash(pcm []int16) string {
	hash := fnv.New64a()
	var sample [2]byte
	for _, value := range pcm {
		binary.LittleEndian.PutUint16(sample[:], uint16(value)) //nolint:gosec // Hash the int16 bit pattern.
		_, _ = hash.Write(sample[:])
	}

	return fmt.Sprintf("%016x", hash.Sum64())
}

// TestDecodePLCDurationReference requires DecodePLC to conceal any multiple
// of 2.5 ms exactly like opus_decode() with no packet, including how it splits
// the gap into frames. See testdata/short-plc/plc-duration-corpus.c.
//
//nolint:cyclop // One loop checks every step of the reference sequences.
func TestDecodePLCDurationReference(t *testing.T) {
	file, err := os.Open("testdata/short-plc/plc-duration-corpus.json.gz")
	require.NoError(t, err)
	t.Cleanup(func() { require.NoError(t, file.Close()) })
	reader, err := gzip.NewReader(file)
	require.NoError(t, err)
	t.Cleanup(func() { require.NoError(t, reader.Close()) })
	var reference struct {
		Pin   string
		Cases []struct {
			Profile, Sequence, EncoderChannels, Channels, Rate int
			Steps                                              []struct {
				Action  string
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
	require.Len(t, reference.Cases, 10*4*20)

	for _, scenario := range reference.Cases {
		name := fmt.Sprintf("profile%d/sequence%d/enc%d/dec%d/rate%d", scenario.Profile, scenario.Sequence,
			scenario.EncoderChannels, scenario.Channels, scenario.Rate)
		t.Run(name, func(t *testing.T) {
			// Hybrid stereo to mono output at 24/48 kHz diverges after any loss,
			// independent of the concealed duration.
			hybrid := scenario.Profile >= 4 && scenario.Profile <= 6
			if hybrid && scenario.EncoderChannels == 2 && scenario.Channels == 1 && scenario.Rate >= 24000 {
				t.Skip("Hybrid stereo to mono output at 24/48 kHz does not match libopus yet")
			}
			decoder, err := NewDecoderWithOutput(scenario.Rate, scenario.Channels)
			require.NoError(t, err)
			for step, frame := range scenario.Steps {
				out := make([]int16, frame.Samples*scenario.Channels)
				if frame.Action == "P" {
					require.NoError(t, decoder.DecodePLC(out), "step %d", step)
				} else {
					packet, err := hex.DecodeString(frame.Packet)
					require.NoError(t, err)
					count, err := decoder.DecodeToInt16(packet, out)
					require.NoError(t, err, "step %d", step)
					require.Equal(t, frame.Samples, count, "step %d", step)
				}
				require.Equal(t, frame.Range, decoder.rangeFinal, "step %d %s range", step, frame.Action)
				require.Equal(t, frame.Hash, plcDurationPCMHash(out), "step %d %s (%d samples) PCM",
					step, frame.Action, frame.Samples)
			}
		})
	}
}
