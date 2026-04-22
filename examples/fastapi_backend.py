import os
from fastapi import FastAPI

app = FastAPI()
INSTANCE_PORT = os.environ.get("PORT", "8001")


@app.get("/")
def root():
    return {
        "message": "hello from backend",
        "port": INSTANCE_PORT,
    }
