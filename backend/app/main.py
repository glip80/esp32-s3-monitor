from fastapi import FastAPI

app = FastAPI(title="panel-hub", docs_url=None, redoc_url=None)


@app.get("/healthz")
def healthz() -> dict:
    return {"ok": True, "sources": {}}
