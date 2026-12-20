# DabbaDB Documentation

**Start here:** [Documentation Index](index.md)

This directory contains all design and API documentation for DabbaDB. The index
provides a navigable table of contents organized by layer (storage engine, access
methods, etc.).

## Directory Structure

```
docs/
├── index.md                    # main documentation index (start here)
├── architecture.md             # overall system architecture
├── installation.md             # build instructions
├── server-and-client.md        # dabbadb serve / connect, dabbadb-web
├── running-tests.md            # test suite usage
├── storage/                    # storage engine documentation
│   ├── README.md
│   ├── common.md
│   ├── disk-manager.md
│   ├── page-directory.md
│   ├── buffer-pool-manager.md
│   └── page-guard.md
├── access_method/               # access method documentation
│   ├── README.md
│   ├── schema.md
│   └── heap.md
├── catalog/                     # catalog documentation
│   ├── README.md
│   └── system-catalog.md
└── execution/                   # query execution documentation
    ├── README.md
    ├── plan-nodes.md
    ├── expressions.md
    └── executors.md
```
