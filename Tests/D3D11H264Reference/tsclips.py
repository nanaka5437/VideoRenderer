"""Extract short progressive luma clips from completed MPEG-TS recordings."""
from io import BytesIO
from pathlib import Path
import sys
import av
import numpy as np


def clip(path, fraction):
    with path.open("rb") as f:
        f.seek(int(path.stat().st_size*fraction)//188*188)
        buf = f.read(12*1024*1024)
    with av.open(BytesIO(buf), format="mpegts") as c:
        st = max(c.streams.video, key=lambda v: v.codec_context.width*v.codec_context.height)
        if st.name != "mpeg2video":
            raise ValueError(st.name)
        frames = []
        graph = av.filter.Graph()
        ready = False
        for i, frame in enumerate(c.decode(st)):
            if i > 100:
                break
            if frame.is_corrupt:
                continue
            if not frames and i < 4:
                continue
            if not frames and not ready:
                graph.link_nodes(graph.add_buffer(template=frame),graph.add("bwdif","mode=send_frame:parity=auto:deint=all"),graph.add("buffersink"))
                graph.configure()
                ready=True
            graph.push(frame)
            try:
                pic = graph.pull()
            except av.error.BlockingIOError:
                continue
            frames.append(pic.to_ndarray(format="yuv420p")[:pic.height].copy())
            if len(frames) == 7:
                return np.stack(frames)
    raise ValueError("no complete GOP")


if __name__=="__main__":
    paths = sorted(Path(sys.argv[1]).glob("*.ts"), key=lambda p:-p.stat().st_size)
    for j in map(int,sys.argv[2:]):
        try:
            a=clip(paths[j],0.34)
            print(j,a.shape,round(a.std(),1))
        except Exception as e:
            print(j,str(e))
