"""Adversarial exact-context witness tests. Historical witness is not approval."""
import copy, pathlib, sys, unittest
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent/'architecture'))
import dependencies as dep
import dependency_witness as w

class WitnessTests(unittest.TestCase):
 def setUp(self):
    p=dep.SCOPE+'/Private/BridgeViewer.cpp'
    self.row={'path':p,'role':'production','kind':'field_method_candidate','symbol':'Owner','context':'Owner . Get ( ) ;','line':4}
    self.base={'schema':dep.SCHEMA,'scope':dep.SCOPE,'revision':dep.BASELINE,'source_tree':dep.BASELINE_TREE,'source_tree_verified':True,'source_files':{p:'a'*40},'rows':[]}
    self.inv={'schema':dep.SCHEMA,'scope':dep.SCOPE,'revision':'b'*40,'source_tree':'c'*40,'source_tree_verified':True,'source_files':{p:'d'*40},'viewer_field_candidates':{'Owner':1},'rows':[self.row]}
    self.report={'candidate_revision':'b'*40,'commit_bound':False,'additions':dep.check(self.base,self.inv)}
    self.entry={**self.report['additions'][0],'classification':'REVIEWED_OWNER_CALL','reason':'exact host owner call','candidate_blob':'d'*40,'candidate_lines':[4],'evidence':[]}
    self.witness={'schema':1,'strict_gate_status':'fail','baseline_revision':dep.BASELINE,'baseline_tree':dep.BASELINE_TREE,'candidate_revision':'b'*40,'candidate_tree':'c'*40,'candidate_commit_bound':False,'source_files':self.inv['source_files'].copy(),'counts':{'REVIEWED_OWNER_CALL':1},'entries':[self.entry]}
 def accept(self):return w.validate(self.witness,self.base,self.inv,self.report)
 def test_valid_review_still_fail(self):
    x=self.accept();self.assertTrue(x['witness_complete']);self.assertEqual(x['strict_gate_status'],'fail');self.assertFalse(x['candidate_commit_bound'])
 def test_unreviewed_new_and_duplicate_count(self):
    self.inv['rows'].append({**self.row,'context':'Owner . Write ( ) ;','line':5}); self.report['additions']=dep.check(self.base,self.inv)
    with self.assertRaises(ValueError):self.accept()
 def test_existing_duplicate_count(self):
    self.inv['rows'].append({**self.row,'line':5});self.entry['candidate_lines']=[4,5]; self.report['additions']=dep.check(self.base,self.inv)
    with self.assertRaises(ValueError):self.accept()
 def test_changed_context_with_same_symbol(self):
    self.inv['rows'][0]['context']='Owner . Reset ( ) ;';self.report['additions']=dep.check(self.base,self.inv)
    with self.assertRaises(ValueError):self.accept()
 def test_forged_report(self):
    self.report['additions']=[]
    with self.assertRaises(ValueError):self.accept()
 def test_tampered_tree_manifest(self):
    self.witness['source_files'][self.row['path']]='e'*40
    with self.assertRaises(ValueError):self.accept()
 def test_stale_owner_source_anchor(self):
    self.entry['candidate_lines']=[99]
    with self.assertRaises(ValueError):self.accept()
 def test_fake_pass_and_metadata(self):
    self.witness['strict_gate_status']='pass'
    with self.assertRaises(ValueError):self.accept()
 def test_unknown_disposition(self):
    self.entry['classification']='APPROVED_ALL'
    with self.assertRaises(ValueError):self.accept()
 def test_wrong_candidate_and_binding(self):
    self.witness['candidate_commit_bound']=True
    with self.assertRaises(ValueError):self.accept()
 def test_duplicate_context(self):
    self.witness['entries'].append(copy.deepcopy(self.entry))
    with self.assertRaises(ValueError):self.accept()
 def test_invalid_base_evidence(self):
    self.entry['evidence']=[{'role':'baseline_candidate_context','path':self.row['path'],'blob':'a'*40,'line':4,'context':'invented'}]
    with self.assertRaises(ValueError):self.accept()
if __name__=='__main__':unittest.main()
