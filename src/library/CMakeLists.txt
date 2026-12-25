# library (T5.9): the browser index (places, indexer thread, change watcher, index file + journal), search and tags
# (ARCHITECTURE §1). Depends on media (probes) and document (the stock device catalog for categories).
pq_add_module(pq_library
  SOURCES
    src/win_util.cpp
    src/index.cpp
    src/scan.cpp
    src/index_file.cpp
    src/indexer.cpp
    src/search.cpp
    src/tags.cpp
    src/usage.cpp  # SP.1: use counts (usage.json)
    src/song_tree.cpp  # SS.1: the songs folder read as a tree
    src/song_map.cpp  # SS.1: … where each of them lies (songs.json)
    src/plugins.cpp  # VP.7: the Plugins category
  DEPS pq_media pq_doc
  PRIVATE_DEPS shell32 ole32
)
