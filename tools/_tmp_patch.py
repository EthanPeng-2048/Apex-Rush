import io

p = r"rush-engine\third_party\rush-physics-core\scene\rpcScene.cpp"
src = io.open(p, "r", encoding="utf-8", newline="").read()
crlf = "\r\n" in src
text = src.replace("\r\n", "\n")

new = """		if ( !entry->mesh.Raycast( &rayCast, &material ) )
			continue;

		if ( material < 0 || (size_t)material >= entry->proxies.size( ) )
			continue;
"""
dbg = """		const bool dbg = rayCast.start.z > 799.0f && rayCast.start.z < 799.6f &&
		                 rayCast.start.x > -9.6f && rayCast.start.x < -8.4f;
		const bool dbgHit = entry->mesh.Raycast( &rayCast, &material );
		if ( dbg )
		{
			static int dbgN = 0;
			if ( dbgN < 24 )
			{
				++dbgN;
				fprintf( stderr,
				         "[dbg] mesh raycast o=(%.4f,%.4f,%.4f) hit=%d mat=%d proxies=%zu t=%.4f toi=%.4f\\n",
				         rayCast.start.x, rayCast.start.y, rayCast.start.z, dbgHit ? 1 : 0, material,
				         entry->proxies.size( ), (double)rayCast.t, (double)rayCast.toi );
			}
		}
		if ( !dbgHit )
			continue;

		if ( material < 0 || (size_t)material >= entry->proxies.size( ) )
			continue;
"""
assert text.count(dbg) == 1, text.count(dbg)
text = text.replace(dbg, new)
out = text.replace("\n", "\r\n") if crlf else text
io.open(p, "w", encoding="utf-8", newline="").write(out)
print("reverted")
