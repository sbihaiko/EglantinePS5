# Guest row padding in async DMA buffer downloads (EDEN_NX2_PORT_DMA_ROW_PADDING)

Port of the row-padding part of upstream Lichii commit e485163bb3 (PR 3595), tracked by issue #294 under parent #261.

## Switch

`EDEN_NX2_PORT_DMA_ROW_PADDING=1` turns the port on. It is off by default. The switch is read once when the GPU starts.

## Behavior with the switch on

1. `TextureCache::DownloadImageIntoBuffer` takes a single copy of a format whose block is 1x1 texel and whose layer and depth are 1.
2. The download covers the copy's rows at the guest row pitch. Bytes between the end of a row and the next row keep their guest value.
3. The download starts at the copy's buffer offset. `BufferDownload::data_offset` records that offset.
4. `TextureCache::PopAsyncFlushes` reads the staged data at the download offset plus `data_offset`. The data offset in the download and the span offset in the flush match.
5. A copy that does not fit inside the download size keeps the previous behavior.

## Behavior with the switch off

`DownloadImageIntoBuffer` keeps the depth-stencil packing path from before. `data_offset` stays 0, so `PopAsyncFlushes` reads the same span as before.

## Limits

- This port makes no speed claim. Issue #267 decides whether to keep the switch, from the baseline in #262.
- The switch controls async downloads only. The synchronous download path is unchanged.
