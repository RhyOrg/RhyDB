# RhyDB App

The `rhydb` executable, which preprocesses data and serves it via an HTTP API.

## Configuration Files

The preprocessing and runtime configuration files are optional and only read when passed via
`--preprocessing-config` / `--runtime-config` (or `RHYDB_PREPROCESSING_CONFIG` / `RHYDB_RUNTIME_CONFIG`). Each option
can also be set via CLI argument or `RHYDB_`-prefixed environment variable, see `rhydb preprocessing --help` and
`rhydb api --help`. The database config (the schema, see [example](../testBaseData/exampleDataset/database_config.yaml))
is required for preprocessing and is read from `database_config.yaml` in the input directory by default.

The precedence is `CLI argument > Environment Variable > Configuration File > Default Value`

## Run The Preprocessing

Mount the input directory (database config and NDJSON data), an output directory and a preprocessing config:

```shell
docker run \
  -v your/input/directory:/preprocessing/input \
  -v your/preprocessing/output:/preprocessing/output \
  -v your/preprocessing_config.yaml:/app/preprocessing_config.yaml \
  ghcr.io/rhyorg/rhydb preprocessing
```

## Run docker container (api)

After preprocessing the data, the api can be started with the following command:

```shell
docker run \
  -p 8081:8081 \
  -v your/preprocessing/output:/data \
  ghcr.io/rhyorg/rhydb api
```

The directory where RhyDB expects the preprocessing output can be overwritten via
`rhydb api --data-directory=/custom/data/directory` or in a corresponding
[configuration file](#configuration-files).
